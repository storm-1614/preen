#include "../tui/pacman_groups.hpp"
#include "preen/package_manager.hpp"
#include "preview.hpp"
#include <atomic>
#include <map>
#include <memory>
#include <set>

namespace preen::gui {
namespace {

QString msg(std::string_view key) { return q(preen::tr(key)); }

class PackagePage final : public QWidget {
    const bool installed;
    const PackageBackend backend = system_package_backend();
    const bool apt = backend == PackageBackend::apt;
    QTreeWidget* list = new QTreeWidget;
    QLineEdit* search = new QLineEdit;
    QSpinBox* policy = new QSpinBox;
    QLabel* summary = new QLabel;
    QLabel* note = new QLabel;
    QPushButton* review = new QPushButton;
    InstalledSoftwareScan scan;
    PackageCachePlan catalog;
    int eligible = 0;
    int packageCount = 0;
    std::stop_source stop;
    QTimer progress;

    template <class Work, class Done> void background(Work work, Done done) {
        using Result = std::invoke_result_t<Work>;
        setEnabled(false);
        summary->setText(t("Working…", "正在处理…"));
        auto* watcher = new QFutureWatcher<Result>(this);
        connect(watcher, &QFutureWatcher<Result>::finished, this, [this, watcher, done] {
            watcher->deleteLater();
            progress.stop();
            setEnabled(true);
            updateSummary();
            try {
                done(watcher->future().takeResult());
            } catch (const std::exception& error) {
                note->setText(q(error.what()));
            }
        });
        watcher->setFuture(QtConcurrent::run(std::move(work)));
    }

    void refresh() {
        list->clear();
        review->setEnabled(false);
        note->clear();
        if (installed) {
            auto inspected = std::make_shared<std::atomic_size_t>(0);
            progress.disconnect(this);
            connect(&progress, &QTimer::timeout, this, [this, inspected] {
                summary->setText(q(trf("installed.progress", inspected->load())));
            });
            progress.start(150);
            background(
                [b = backend, inspected, token = stop.get_token()] {
                    const auto& manager = package_manager(b);
                    PackageScanOptions options;
                    options.stop = token;
                    options.progress = [inspected](std::size_t count) { inspected->store(count); };
                    return manager.scan_installed(options, manager.runner());
                },
                [this](InstalledSoftwareScan result) {
                    scan = std::move(result);
                    renderInstalled();
                });
        } else {
            std::optional<PackageCachePolicy> rule;
            if (!apt)
                rule = PackageCachePolicy{static_cast<unsigned>(policy->value()), {}};
            preview(rule, false);
        }
    }

    void preview(std::optional<PackageCachePolicy> rule, bool selected) {
        background(
            [b = backend, rule] {
                const auto& manager = package_manager(b);
                return manager.preview_cache(rule, manager.runner());
            },
            [this, selected](PackageCachePlan result) {
                if (selected) {
                    if (!result.error.empty())
                        note->setText(q(result.error));
                    else if (result.candidates.empty())
                        note->setText(msg("pacman.changed"));
                    else
                        confirmCache(std::move(result));
                } else {
                    catalog = std::move(result);
                    renderCache();
                }
            });
    }

    static void selectable(QTreeWidgetItem* item, std::uint64_t size) {
        item->setData(0, Qt::UserRole, QVariant::fromValue<qulonglong>(size));
        item->setCheckState(0, Qt::Unchecked);
    }

    static void archive(QTreeWidgetItem* parent, const PackageCacheFile& file) {
        auto* child =
            new QTreeWidgetItem(parent, {q(file.path.filename().native()), bytes(file.estimated_bytes)});
        child->setToolTip(0, q(file.path.native()));
        if (q(file.path.native()).toStdString() == file.path.native())
            child->setData(0, Qt::UserRole + 1, q(file.path.native()));
    }

    struct Group {
        QTreeWidgetItem* item = nullptr;
        std::uint64_t size = 0;

        void append(QTreeWidget* tree, const QString& label, std::uint64_t amount) {
            if (!item) {
                item = new QTreeWidgetItem(tree, {label});
                item->setIcon(0, tree->style()->standardIcon(QStyle::SP_DirIcon));
            }
            size += amount;
        }

        void finish() const {
            item->setText(0, item->text(0) + "  ·  " + QString::number(item->childCount()));
            item->setText(1, bytes(size));
        }
    };

    void renderCache() {
        QSignalBlocker block(list);
        if (!catalog.error.empty()) {
            note->setText(q(catalog.error));
        } else if (apt) {
            note->setText(aptScope());
            std::map<std::filesystem::path, Group> folders;
            for (const auto& file : catalog.candidates) {
                const auto dir = file.path.parent_path();
                auto& group = folders[dir];
                group.append(list, q(dir.filename().native()), file.estimated_bytes);
                group.item->setToolTip(0, q(dir.native()));
                archive(group.item, file);
            }
            for (const auto& [dir, group] : folders)
                group.finish();
        } else {
            note->setText(msg(!policy->value() ? "pacman.keep_zero" : "pacman.scope"));
            for (const auto& group : ui::package_groups(catalog)) {
                auto* parent = new QTreeWidgetItem(list, {q(group.name), bytes(group.estimated_bytes),
                                                          QString::number(group.archives.size())});
                selectable(parent, group.estimated_bytes);
                for (auto index : group.archives)
                    archive(parent, catalog.candidates[index]);
            }
        }
        filter();
    }

    QString aptScope() const {
        auto scope = msg("apt.cache_scope");
        if (catalog.partial_unreadable)
            scope += "\n" + msg("apt.cache_partial");
        return scope;
    }

    void renderInstalled() {
        QSignalBlocker block(list);
        std::uint64_t ignored = 0;
        const auto old = selected(ignored);
        const std::set<std::string> previous(old.begin(), old.end());
        list->clear();
        eligible = packageCount = 0;
        QStringList notes;
        if (!scan.error.empty())
            notes << q(scan.error);
        else {
            if (!scan.access_time_tracking)
                notes << msg("installed.no_evidence");
            if (!scan.issues.empty())
                notes << q(trf("installed.issues", scan.issues.size()));
            std::map<PackageDisuseState, Group> groups;
            for (const auto& row : classify_installed_software(scan, policy->value())) {
                const auto& p = row.package;
                const auto date =
                    p.access_time_evidence
                        ? QDateTime::fromSecsSinceEpoch(p.last_used_at).toString("yyyy-MM-dd HH:mm")
                        : QString("—");
                ++packageCount;
                auto& group = groups[row.state];
                group.append(list, msg(package_disuse_state_key(row.state)), p.installed_bytes);
                auto* item = new QTreeWidgetItem(
                    group.item, {q(p.name), bytes(p.installed_bytes), date, q(p.version)});
                if (row.state == PackageDisuseState::unused) {
                    selectable(item, p.installed_bytes);
                    if (previous.contains(p.name))
                        item->setCheckState(0, Qt::Checked);
                    ++eligible;
                }
            }
            for (const auto& [state, group] : groups) {
                group.finish();
                group.item->setExpanded(state == PackageDisuseState::unused);
            }
            if (!list->topLevelItemCount())
                notes << msg("installed.empty");
        }
        note->setText(notes.join("\n"));
        filter();
    }

    void filter() {
        const auto query = search->text().trimmed();
        for (int i = 0; i < list->topLevelItemCount(); ++i) {
            auto* parent = list->topLevelItem(i);
            // Pacman policies always cover an entire package, including its signatures.
            const bool wholePackage = !installed && !apt;
            const bool match = parent->text(0).contains(query, Qt::CaseInsensitive);
            bool visible = false;
            for (int j = 0; j < parent->childCount(); ++j) {
                auto* child = parent->child(j);
                const bool show =
                    wholePackage ? match : child->text(0).contains(query, Qt::CaseInsensitive);
                child->setHidden(!show);
                visible |= show;
            }
            parent->setHidden(!visible);
            if (!query.isEmpty() && visible && !wholePackage)
                parent->setExpanded(true);
        }
        updateSummary();
    }

    QList<QTreeWidgetItem*> selectableRows() const {
        QList<QTreeWidgetItem*> rows;
        for (int i = 0; i < list->topLevelItemCount(); ++i) {
            auto* parent = list->topLevelItem(i);
            if (parent->isHidden())
                continue;
            if (!installed) {
                if (!apt)
                    rows << parent;
                continue;
            }
            for (int j = 0; j < parent->childCount(); ++j) {
                auto* item = parent->child(j);
                if (!item->isHidden() && item->data(0, Qt::CheckStateRole).isValid())
                    rows << item;
            }
        }
        return rows;
    }

    void toggleVisible() {
        QSignalBlocker block(list);
        const auto visible = selectableRows();
        const bool all =
            std::ranges::all_of(visible, [](auto* item) { return item->checkState(0) == Qt::Checked; });
        for (auto* item : visible)
            item->setCheckState(0, all ? Qt::Unchecked : Qt::Checked);
        updateSummary();
    }

    std::vector<std::string> selected(std::uint64_t& estimate) const {
        std::vector<std::string> names;
        for (const auto* item : selectableRows()) {
            if (item->checkState(0) == Qt::Checked) {
                names.push_back(item->text(0).toStdString());
                estimate += item->data(0, Qt::UserRole).toULongLong();
            }
        }
        return names;
    }

    void updateSummary() {
        if (apt && !installed) {
            summary->setText(q(trf("apt.cache_summary", catalog.candidates.size(),
                                   format_bytes(catalog.estimated_bytes()))));
            review->setEnabled(catalog.error.empty() &&
                               (!catalog.candidates.empty() || catalog.partial_unreadable));
            return;
        }
        std::uint64_t estimate = 0;
        const auto count = selected(estimate).size();
        review->setEnabled(count > 0);
        summary->setText(
            installed
                ? q(trf("installed.summary", eligible, packageCount, format_bytes(estimate)))
                : q(trf("pacman.selection", count, list->topLevelItemCount(), format_bytes(estimate))));
    }

    void confirmCache(PackageCachePlan plan) {
        QStringList details;
        if (apt)
            details << aptScope() << summary->text();
        else {
            details << q(trf("pacman.confirm_summary", plan.policy.packages.size(),
                             plan.candidates.size(), format_bytes(plan.estimated_bytes())))
                    << msg("pacman.recompute");
            if (!plan.policy.keep)
                details << msg("pacman.keep_zero");
        }
        for (const auto& file : plan.candidates)
            details << bytes(file.estimated_bytes) + "    " + q(file.path.native());
        if (!confirm(this, t("Clear package cache?", "清理软件包缓存？"), details.join("\n")))
            return;
        const auto count = plan.candidates.size();
        background(
            [plan = std::move(plan)] {
                const auto& manager = package_manager(plan.backend);
                return manager.clean_cache(plan, manager.runner());
            },
            [this, count](PackageCacheCleanupReport report) {
                auto result =
                    apt ? msg("apt.cache_done") : q(trf("pacman.result", report.missing_after, count));
                if (report.state == PackageCacheCleanupState::changed)
                    result = msg(apt ? "apt.cache_changed" : "pacman.changed");
                if (!report.error.empty())
                    result = q(report.error);
                QMessageBox::information(this, review->text(), result);
                refresh();
            });
    }

    void reviewSelection() {
        if (apt && !installed)
            return confirmCache(catalog);
        std::uint64_t estimate = 0;
        auto names = selected(estimate);
        if (names.empty())
            return;
        const auto value = static_cast<unsigned>(policy->value());
        if (!installed)
            return preview(PackageCachePolicy{value, std::move(names)}, true);
        auto plan = preview_package_removal(scan, names, value);
        if (!plan.error.empty())
            return note->setText(q(plan.error));
        QStringList details{q(trf("installed.confirm_summary", plan.packages.size(),
                                  format_bytes(plan.estimated_bytes))),
                            msg(apt ? "apt.result_note" : "installed.result_note")};
        for (const auto& pkg : plan.packages)
            details << q(pkg.name) + "    " + q(pkg.version) + "    " + bytes(pkg.installed_bytes);
        if (!confirm(this, msg("installed.confirm"), details.join("\n")))
            return;
        background([plan = std::move(plan)] { return remove_packages(plan); },
                   [this, count = names.size()](PackageRemovalReport report) {
                       auto result = report.state == PackageRemovalState::changed
                                         ? msg("installed.changed")
                                         : q(trf("installed.result", report.removed, count));
                       if (!report.error.empty())
                           result += "\n" + q(report.error);
                       QMessageBox::information(this, review->text(), result);
                       refresh();
                   });
    }

  public:
    ~PackagePage() override { stop.request_stop(); }

    explicit PackagePage(bool software) : installed(software) {
        connect(qApp, &QCoreApplication::aboutToQuit, this, [this] { stop.request_stop(); });
        auto* layout = new QVBoxLayout(this);
        auto* tools = new QHBoxLayout;
        tools->addWidget(new QLabel(apt ? "APT" : "Pacman"));
        search->setPlaceholderText(t("Filter packages", "筛选软件包"));
        search->setClearButtonEnabled(true);
        tools->addWidget(search, 1);
        policy->setParent(this);
        if (installed || !apt) {
            tools->addWidget(new QLabel(installed ? t("Unused days", "闲置天数")
                                                  : t("Versions to keep", "保留版本数")));
            policy->setRange(installed ? 1 : 0, installed ? int(kMaximumUnusedDays) : INT_MAX);
            policy->setKeyboardTracking(false);
            policy->setValue(installed ? kDefaultUnusedDays : configured_pacman_keep());
            tools->addWidget(policy);
            connect(policy, &QSpinBox::valueChanged, this, [this] {
                if (installed)
                    renderInstalled();
                else
                    refresh();
            });
            auto* toggle = new QPushButton(t("Toggle all", "全选 / 清空"));
            tools->addWidget(toggle);
            connect(toggle, &QPushButton::clicked, this, &PackagePage::toggleVisible);
        } else
            policy->hide();
        auto* reload = new QPushButton(t("Refresh", "刷新"));
        tools->addWidget(reload);
        layout->addLayout(tools);
        note->setWordWrap(true);
        note->setTextFormat(Qt::PlainText);
        layout->addWidget(note);
        QStringList columns{apt && !installed ? t("Archive", "归档") : t("Package", "软件包"),
                            t("Size", "大小")};
        if (installed)
            columns << t("Last access", "最后访问") << t("Version", "版本");
        else if (!apt)
            columns << t("Files", "文件数");
        list->setHeaderLabels(columns);
        list->setRootIsDecorated(true);
        onFileActivation(list, [this](QTreeWidgetItem* row) {
            auto path = row->data(0, Qt::UserRole + 1).toString();
            if (!path.isEmpty())
                openFile(this, path);
        });
        list->setUniformRowHeights(true);
        list->header()->setStretchLastSection(false);
        list->header()->setSectionResizeMode(QHeaderView::ResizeToContents);
        list->header()->setSectionResizeMode(0, QHeaderView::Stretch);
        layout->addWidget(list, 1);
        auto* footer = new QHBoxLayout;
        summary->setWordWrap(true);
        footer->addWidget(summary, 1);
        review->setText(installed ? t("Review removal", "预览卸载")
                        : apt     ? t("Review full cache", "预览全部缓存")
                                  : t("Review cleanup", "预览清理"));
        review->setObjectName("primary");
        footer->addWidget(review);
        layout->addLayout(footer);
        connect(search, &QLineEdit::textChanged, this, &PackagePage::filter);
        connect(reload, &QPushButton::clicked, this, &PackagePage::refresh);
        connect(list, &QTreeWidget::itemChanged, this, &PackagePage::updateSummary);
        connect(review, &QPushButton::clicked, this, &PackagePage::reviewSelection);
        refresh();
    }
};
} // namespace

QWidget* packages(bool installed) { return new PackagePage(installed); }
} // namespace preen::gui
