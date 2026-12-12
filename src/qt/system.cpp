#include "preen/journal_cleanup.hpp"
#include "preen/log_cleanup.hpp"
#include "preen/system_cache.hpp"
#include "preview.hpp"

#include <algorithm>
#include <map>
#include <variant>

namespace preen::gui {
namespace {
using Caches = std::vector<SystemCacheEntry>;
using Plan = std::variant<Caches, JournalPlan, LogPlan>;

QString modified(std::time_t seconds) {
    return seconds ? QDateTime::fromSecsSinceEpoch(seconds).toString("yyyy-MM-dd HH:mm") : "—";
}

QString execute(const Plan& plan) {
    if (const auto* caches = std::get_if<Caches>(&plan)) {
        const auto outcomes = clean_system_caches(*caches);
        const auto cleaned = std::ranges::count_if(outcomes, &SystemCacheOutcome::cleaned);
        QStringList lines{q(trf("system_cache.result", cleaned, outcomes.size()))};
        for (const auto& result : outcomes) {
            lines << q(system_cache_label(result.id)) + "   ·   " +
                         q(result.cleaned ? tr("system_cache.cleaned") : result.error);
        }
        return lines.join('\n');
    }
    if (const auto* journal = std::get_if<JournalPlan>(&plan)) {
        const auto report = clean_journal(*journal);
        if (report.state == JournalCleanupState::failed)
            return q(trf("journal.error", report.error));
        const auto freed = report.before_bytes - std::min(report.before_bytes, report.after_bytes);
        return q(trf("journal.result", format_bytes(report.before_bytes),
                     format_bytes(report.after_bytes), format_bytes(freed))) +
               (report.error.empty() ? QString{} : "\n" + q(report.error));
    }

    const auto report = clean_logs(std::get<LogPlan>(plan), run_log_command);
    QString result = q(trf("log.result", format_bytes(report.before_bytes),
                           format_bytes(report.after_bytes), format_bytes(report.removed_bytes)));
    result += t("\n%1 logs trimmed · %2 images removed · %3 skipped",
                "\n已截短 %1 份日志 · 已删除 %2 张图片 · 跳过 %3 项")
                  .arg(report.truncated_files)
                  .arg(report.removed_images)
                  .arg(report.skipped_files);
    if (!report.error.empty())
        result += "\n" + q(trf("log.error", report.error));
    return result;
}

class SystemPage final : public QWidget {
    QComboBox* source = new QComboBox(this);
    QComboBox* days = new QComboBox(this);
    QLabel* scope = new QLabel(this);
    QLabel* summary = new QLabel(this);
    QTreeWidget* list = new QTreeWidget(this);
    QPushButton* apply = new QPushButton(t("Review cleanup", "预览清理"), this);
    Plan plan;
    std::vector<QTreeWidgetItem*> cacheRows;
    bool logs;

    template <class Work, class Done> void start(Work work, Done done) {
        using Result = std::invoke_result_t<Work>;
        auto* watcher = new QFutureWatcher<Result>(this);
        setEnabled(false);
        connect(watcher, &QFutureWatcher<Result>::finished, this, [this, watcher, done] {
            watcher->deleteLater();
            setEnabled(true);
            try {
                done(watcher->result());
            } catch (const std::exception& error) {
                apply->setEnabled(false);
                summary->setText(q(error.what()));
            }
        });
        watcher->setFuture(QtConcurrent::run(std::move(work)));
    }

    void refresh() {
        summary->setText(t("Scanning…", "正在扫描…"));
        scope->clear();
        cacheRows.clear();
        list->clear();
        apply->setEnabled(false);
        const auto retention = days->currentData().toUInt();
        const auto folder = source->currentData().toString().toStdString();
        start(
            [cache = !logs, journal = source->currentIndex() == 0, folder, retention]() -> Plan {
                if (cache)
                    return discover_system_caches();
                if (journal)
                    return preview_journal("/var/log/journal", {retention});
                return preview_logs(LogPolicy{retention, folder});
            },
            [this](Plan result) {
                plan = std::move(result);
                render();
            });
    }

    // Keep the hierarchy purely presentational. Cleanup still uses only core
    // snapshots and whitelist IDs, never paths reconstructed from display text.
    struct FolderTree {
        using Path = std::filesystem::path;
        struct Folder {
            QTreeWidgetItem* node = nullptr;
            std::uint64_t size = 0;
            std::uint64_t reclaimable = 0;
        };
        QTreeWidget* view;
        Path base;
        std::map<Path, Folder> folders{};

        QTreeWidgetItem* directory(const Path& path, std::uint64_t size, std::uint64_t reclaimable) {
            auto* parent = view->invisibleRootItem();
            auto current = base;
            auto add = [&] {
                auto& folder = folders[current];
                if (!folder.node) {
                    folder.node = new QTreeWidgetItem(parent, {q(current.filename().native())});
                    folder.node->setIcon(0, view->style()->standardIcon(QStyle::SP_DirIcon));
                    folder.node->setToolTip(0, q(current.native()));
                }
                folder.size += size;
                folder.reclaimable += reclaimable;
                parent = folder.node;
            };
            add();
            for (const auto& part : path.lexically_relative(base)) {
                if (part == ".")
                    continue;
                current /= part;
                add();
            }
            return parent;
        }

        void file(const Path& name, std::time_t time, std::uint64_t size, std::uint64_t reclaimable,
                  QString note = {}) {
            auto* parent = directory(name.parent_path(), size, reclaimable);
            auto* item = new QTreeWidgetItem(parent, {q(name.filename().native()) + note, modified(time),
                                                      bytes(size), bytes(reclaimable)});
            item->setIcon(0, view->style()->standardIcon(QStyle::SP_FileIcon));
            item->setToolTip(0, q(name.native()) + note);
            if (q(name.native()).toStdString() == name.native())
                item->setData(0, Qt::UserRole + 1, q(name.native()));
        }

        void finish(bool logs) {
            for (const auto& [path, folder] : folders) {
                folder.node->setText(2, bytes(folder.size));
                if (logs)
                    folder.node->setText(3, bytes(folder.reclaimable));
                else
                    folder.node->setFlags(folder.node->flags() | Qt::ItemIsAutoTristate |
                                          Qt::ItemIsUserCheckable);
                folder.node->setExpanded(path == base);
            }
        }
    };

    Caches selected() const {
        Caches result;
        const auto& entries = std::get<Caches>(plan);
        for (std::size_t i = 0; i < cacheRows.size(); ++i) {
            if (cacheRows[i]->checkState(0) == Qt::Checked)
                result.push_back(entries.at(i));
        }
        return result;
    }

    void updateSelection() {
        auto chosen = selected();
        std::uint64_t size = 0;
        for (const auto& entry : chosen)
            size += entry.bytes;
        summary->setText(list->topLevelItemCount()
                             ? q(trf("system_cache.summary", chosen.size(), format_bytes(size)))
                             : q(preen::tr("system_cache.nothing")));
        apply->setEnabled(!chosen.empty());
    }

    void render() {
        QSignalBlocker block(list);
        if (auto* caches = std::get_if<Caches>(&plan)) {
            scope->setText(t("Only these system cache folders can be cleared. Their contents will be "
                             "regenerated as needed.",
                             "仅可清理下列系统缓存目录。系统会在需要时重新生成缓存。"));
            FolderTree tree{list, "/var/cache"};
            for (const auto& entry : *caches) {
                auto* parent = tree.directory(entry.path.parent_path(), entry.bytes, 0);
                auto* item = new QTreeWidgetItem(
                    parent, {q(system_cache_label(entry.id)), q(entry.path.filename().native()),
                             bytes(entry.bytes),
                             entry.issues ? q(trf("system_cache.issues", entry.issues)) : ""});
                item->setToolTip(0, q(entry.path.native()));
                item->setIcon(0, style()->standardIcon(QStyle::SP_DirIcon));
                item->setCheckState(0, Qt::Unchecked);
                cacheRows.push_back(item);
            }
            tree.finish(false);
            updateSelection();
        } else if (auto* journal = std::get_if<JournalPlan>(&plan)) {
            days->setEnabled(true);
            scope->setText(q(trf("journal.policy", journal->policy.days)));
            FolderTree tree{list, "/var/log/journal"};
            for (const auto& file : journal->files)
                tree.file(file.path, file.modified_at, file.bytes, file.bytes);
            tree.finish(true);
            summary->setText(!journal->error.empty()
                                 ? q(journal->error)
                                 : q(trf("journal.usage", format_bytes(journal->usage_bytes),
                                         format_bytes(journal->estimated_bytes))));
            if (journal->error.empty() && journal->files.empty())
                scope->setText(q(preen::tr("journal.nothing")));
            apply->setEnabled(journal->error.empty() && !journal->files.empty());
        } else {
            const auto& files = std::get<LogPlan>(plan);
            days->setEnabled(files.adjustable_retention);
            scope->setText(q(preen::tr(files.clipse_images ? "log.clipboard_scope" : "log.scope")));
            FolderTree tree{list, files.policy.config_folder.empty() ? std::filesystem::path("/var/log")
                                                                     : files.policy.config_folder};
            for (const auto& file : files.files) {
                QString note;
                if (file.rule.retention_days)
                    note += "   " + q(trf("log.fixed_retention", *file.rule.retention_days));
                if (!file.error.empty())
                    note += "   " + q(file.error);
                tree.file(file.path, file.modified_at, file.bytes, file.reclaimable_bytes, note);
            }
            if (const auto& images = files.clipse_images) {
                const auto path = tree.base / "tmp_files";
                auto* folder = tree.directory(path, 0, 0);
                auto note = "   " + q(trf("log.clipboard_image_count", files.image_count())) + "   " +
                            q(trf("log.fixed_retention", images->retention_days)) + "   " +
                            q(images->error);
                folder->setText(0, folder->text(0) + note);
                folder->setToolTip(0, q(path.native()) + note);
                for (const auto index : images->eligible) {
                    const auto& image = images->files.candidates().at(index);
                    tree.file(path / image.relative_path, 0, image.estimated_bytes,
                              image.estimated_bytes);
                }
            }
            tree.finish(true);
            summary->setText(
                !files.error.empty()
                    ? q(files.error)
                    : q(trf("log.summary", files.files.size() + files.image_count(),
                            format_bytes(files.total_bytes), format_bytes(files.estimated_bytes))));
            apply->setEnabled(files.error.empty() && (files.estimated_bytes || files.image_count()));
        }
    }

    void review() {
        Plan chosen = logs ? plan : Plan(selected());
        QStringList details;
        if (auto* caches = std::get_if<Caches>(&chosen)) {
            details << summary->text() << q(preen::tr("system_cache.auth"));
            for (const auto& entry : *caches)
                details << q(entry.path.native()) + "   " + bytes(entry.bytes);
        } else if (auto* journal = std::get_if<JournalPlan>(&chosen)) {
            details << q(trf("journal.confirm_summary", journal->files.size(),
                             format_bytes(journal->estimated_bytes), journal->policy.days))
                    << scope->text() << q(preen::tr("journal.auth"));
            for (const auto& file : journal->files)
                details << q(file.path.native());
        } else {
            const auto& files = std::get<LogPlan>(chosen);
            details << scope->text();
            if (files.policy.config_folder.empty())
                details << q(preen::tr("log.auth"));
            unsigned count = 0;
            for (const auto& file : files.files) {
                if (!file.reclaimable_bytes)
                    continue;
                ++count;
                details << q(file.path.native()) + "   " +
                               t("Keep %1 days", "保留 %1 天")
                                   .arg(file.rule.retention_days.value_or(files.policy.days));
            }
            if (files.image_count()) {
                details << q(trf("log.fixed_retention", files.clipse_images->retention_days));
                for (auto i : files.clipse_images->eligible)
                    details << q(files.clipse_images->files.candidates().at(i).relative_path.native());
            }
            details.prepend(files.image_count() ? q(trf("log.mixed_confirm", count, files.image_count(),
                                                        format_bytes(files.estimated_bytes)))
                                                : q(trf("log.confirm_summary", count,
                                                        format_bytes(files.estimated_bytes))));
        }
        if (!confirm(this, t("Confirm cleanup", "确认清理"), details.join('\n')))
            return;
        summary->setText(t("Cleaning…", "正在清理…"));
        start([chosen = std::move(chosen)] { return execute(chosen); },
              [this](QString result) {
                  QMessageBox report(QMessageBox::Information, t("Cleanup results", "清理结果"), result,
                                     QMessageBox::Ok, this);
                  report.setTextFormat(Qt::PlainText);
                  report.exec();
                  refresh();
              });
    }

  public:
    explicit SystemPage(bool showLogs) : logs(showLogs) {
        auto* layout = new QVBoxLayout(this);
        auto* controls = new QHBoxLayout;
        auto* footer = new QHBoxLayout;
        auto* reload = new QPushButton(t("Refresh", "刷新"));
        layout->addLayout(controls);
        layout->addWidget(scope);
        layout->addWidget(list, 1);
        layout->addLayout(footer);
        footer->addWidget(summary, 1);
        footer->addWidget(apply);
        apply->setObjectName("primary");
        for (auto* label : {scope, summary}) {
            label->setWordWrap(true);
            label->setTextFormat(Qt::PlainText);
        }
        list->setRootIsDecorated(true);
        onFileActivation(list, [this](QTreeWidgetItem* row) {
            auto path = row->data(0, Qt::UserRole + 1).toString();
            if (!path.isEmpty())
                openFile(this, path);
        });
        list->setIndentation(20);
        list->setUniformRowHeights(true);
        source->setVisible(logs);
        days->setVisible(logs);
        if (logs) {
            source->addItem(q(preen::tr("logs.menu_journal")));
            source->addItem(q(preen::tr("logs.menu_files")));
            for (const auto& rule : default_cleanup_rules().logs) {
                const auto path = q(rule.root.native());
                if (rule.user_config && !path.isEmpty() && source->findData(path) == -1)
                    source->addItem(q(rule.label), path);
            }
            for (int n : {1, 3, 7, 14, 30, 60, 90, 180, 365})
                days->addItem(t("Keep %1 days", "保留 %1 天").arg(n), n);
            days->setCurrentIndex(4);
            for (const auto step : {-1, 1}) {
                auto* shortcut = new QShortcut(
                    QKeySequence(step < 0 ? Qt::Key_BracketLeft : Qt::Key_BracketRight), this);
                shortcut->setContext(Qt::WidgetWithChildrenShortcut);
                connect(shortcut, &QShortcut::activated, this, [this, step] {
                    if (days->isEnabled())
                        days->setCurrentIndex(
                            std::clamp(days->currentIndex() + step, 0, days->count() - 1));
                });
            }
            controls->addWidget(source);
            controls->addWidget(days);
            list->setHeaderLabels({t("File or folder", "文件或目录"), t("Modified", "修改时间"),
                                   t("Size", "占用"), t("Reclaimable", "可释放")});
            connect(source, &QComboBox::currentIndexChanged, this, &SystemPage::refresh);
            connect(days, &QComboBox::currentIndexChanged, this, &SystemPage::refresh);
        } else {
            auto* toggle = new QPushButton(t("Select all / none", "全选 / 取消全选"));
            controls->addWidget(toggle);
            list->setHeaderLabels({t("Cache", "缓存"), t("Directory", "目录"), t("Size", "占用"),
                                   t("Read issues", "读取问题")});
            connect(list, &QTreeWidget::itemChanged, this, &SystemPage::updateSelection);
            connect(toggle, &QPushButton::clicked, this, [this] {
                const auto count = cacheRows.size();
                const auto mark = selected().size() == count ? Qt::Unchecked : Qt::Checked;
                QSignalBlocker block(list);
                for (auto* item : cacheRows)
                    item->setCheckState(0, mark);
                updateSelection();
            });
        }
        controls->addStretch();
        controls->addWidget(reload);
        list->header()->setStretchLastSection(false);
        list->header()->setSectionResizeMode(QHeaderView::ResizeToContents);
        list->header()->setSectionResizeMode(0, QHeaderView::Stretch);
        connect(reload, &QPushButton::clicked, this, &SystemPage::refresh);
        connect(apply, &QPushButton::clicked, this, &SystemPage::review);
        refresh();
    }
};
} // namespace

QWidget* systemPage(bool logs) { return new SystemPage(logs); }
} // namespace preen::gui
