#include "preen/app_cleanup.hpp"
#include "preen/disk_sources.hpp"
#include "preview.hpp"
#include "ui.hpp"
#include <atomic>
#include <unordered_map>

namespace preen::gui {
namespace {
namespace fs = std::filesystem;

struct Snapshot {
    FileCleanupPlan plan;
    std::vector<AppDataTarget> apps;
    AppFileListing files;
    std::atomic_uint64_t visited{0};
    std::atomic_size_t total{0};
};

struct Row : QTreeWidgetItem {
    std::optional<std::size_t> index;
    bool selectable = false;
    int available = 0;
    int marked = 0;
    fs::path path;
    bool folder = false;
    bool wholeDirectory = false;
    bool expandedBeforeSearch = false;
    bool preview = false;
    std::uint64_t size = 0;

    bool operator<(const QTreeWidgetItem& other) const override {
        if (treeWidget()->sortColumn() == 1)
            return size < static_cast<const Row&>(other).size;
        return QTreeWidgetItem::operator<(other);
    }
};

class CachePage final : public QWidget {
    const bool apps;
    std::optional<AppDataTarget> target;
    std::vector<CacheLocation> roots;
    std::shared_ptr<Snapshot> data;
    int shown = 0;
    int selectedCount = 0;
    std::uint64_t selectedSize = 0;
    bool filtering = false;
    std::vector<bool> selected;
    std::optional<fs::path> pending;
    std::stop_source stop;
    QTimer progress;
    bool busy = false;
    QList<QWidget*> controls;
    QTreeWidget* tree = new QTreeWidget;
    QComboBox* location = new QComboBox;
    QComboBox* age = new QComboBox;
    QLineEdit* filter = new QLineEdit;
    QPushButton* open = new QPushButton(t("Browse files", "浏览文件"));
    QPushButton* apply = new QPushButton;
    QPushButton* errors = new QPushButton;
    QPushButton* cancel = new QPushButton(t("Cancel", "取消"));
    QLabel* summary = new QLabel;
    QLabel* context = new QLabel;
    QLabel* detail = new QLabel;
    FilePane* pane = new FilePane;

    const CacheLocation& root() const { return roots.at(location->currentIndex()); }

    template <class Task, class Done> void run(Task task, Done done, bool scanning) {
        busy = true;
        for (auto widget : controls)
            widget->setEnabled(false);
        apply->setEnabled(false);
        open->setEnabled(false);
        if (scanning && apps) {
            cancel->setVisible(true);
            cancel->setEnabled(true);
        }
        summary->setText(scanning ? t("Scanning…", "正在扫描…") : t("Working…", "正在处理…"));
        auto watcher = new QFutureWatcher<QString>(this);
        connect(watcher, &QFutureWatcher<QString>::finished, this, [this, watcher, done, scanning] {
            busy = false;
            progress.stop();
            progress.disconnect(this);
            for (auto widget : controls)
                widget->setEnabled(true);
            cancel->hide();
            watcher->deleteLater();
            const auto failure = watcher->result();
            if (pending && scanning) {
                const auto path = *pending;
                pending.reset();
                focus(path);
            } else if (!failure.isEmpty()) {
                summary->setText(failure);
                apply->setEnabled(false);
            } else {
                done();
                if (!busy && pending) {
                    auto path = *pending;
                    pending.reset();
                    focus(path);
                }
            }
        });
        watcher->setFuture(QtConcurrent::run([task] {
            try {
                task();
                return QString{};
            } catch (const std::exception& e) {
                return q(e.what());
            }
        }));
    }

    void scan() {
        tree->clear();
        detail->clear();
        pane->select({});
        pane->hide();
        selected.clear();
        errors->hide();
        apply->setEnabled(false);
        open->setEnabled(false);
        selectedCount = 0;
        selectedSize = 0;
        filtering = false;
        filter->clear();
        auto next = std::make_shared<Snapshot>();
        data.reset();
        stop = {};
        if (apps) {
            connect(&progress, &QTimer::timeout, this, [this, next] {
                const auto n = next->visited.load();
                summary->setText(target ? q(trf("app.files.progress", n))
                                        : q(trf("app.progress", n, next->total.load())));
            });
            progress.start(180);
        }
        const auto source = apps ? CacheLocation{} : root();
        run(
            [next, source, isApp = apps, item = target, token = stop.get_token()] {
                if (item)
                    next->files =
                        list_app_files(*item, token, [next](auto visited) { next->visited = visited; });
                else if (isApp)
                    next->apps =
                        scan_app_data(default_app_rules(), {}, token, [next](auto done, auto total) {
                            next->visited = done;
                            next->total = total;
                        });
                else
                    next->plan = preview_user_cache(source.path, default_cleanup_rules(), source.base);
            },
            [this, next] {
                if (stop.stop_requested()) {
                    summary->setText(t("Scan cancelled", "已取消扫描"));
                    return;
                }
                data = next;
                selected.resize(target ? data->files.files.size()
                                : apps ? data->apps.size()
                                       : data->plan.candidates().size());
                render();
            },
            true);
    }

    void preview(Row* row) {
        pane->select({});
        pane->hide();
        detail->clear();
        open->setEnabled(row && !row->folder && ((apps && !target) || row->wholeDirectory));
        if (!row)
            return;
        detail->setText(row->toolTip(0));
        if (row->wholeDirectory)
            detail->setText(detail->text() + "\n" +
                            t("This rule cleans the directory as a unit. Double-click to inspect it.",
                              "该规则按整个目录清理，双击可只读浏览内容。"));
        if (row->preview && q(row->path.native()).toStdString() == row->path.native()) {
            detail->clear();
            pane->show();
            pane->select(q(row->path.native()), row->text(1));
        }
    }

    void render() {
        if (!data)
            return;
        tree->setUpdatesEnabled(false);
        tree->setSortingEnabled(false);
        tree->clear();
        filtering = false;
        context->setText(
            target ? q(target->app_name + " · " + target->label)
            : apps ? q(preen::tr("app.subtitle"))
                   : t("Select files or folders to review.", "勾选文件或文件夹后查看清理计划。"));

        // Assemble detached branches so inserts don't trigger model updates or sorting.
        QList<QTreeWidgetItem*> top;
        std::unordered_map<fs::path, Row*> branches;
        const auto icon = style()->standardIcon(QStyle::SP_DirIcon);
        auto branch = [&](const fs::path& key, QString name, Row* parent) {
            auto [it, fresh] = branches.try_emplace(key, nullptr);
            if (fresh) {
                auto row = it->second = new Row;
                row->folder = true;
                row->setText(0, name);
                row->setIcon(0, icon);
                if (parent)
                    parent->addChild(row);
                else
                    top << row;
            }
            return it->second;
        };
        auto directory = [&](const fs::path& path) {
            Row* parent = nullptr;
            fs::path key;
            for (const auto& part : path) {
                if (part == "." || part.empty())
                    continue;
                key /= part;
                parent = branch(key, q(part.native()), parent);
            }
            return parent;
        };
        auto leaf = [&](Row* parent, QString name, QString info, std::uint64_t size, std::size_t index,
                        fs::path path, bool canPreview, bool enabled, QString tooltip) {
            auto row = new Row;
            row->path = std::move(path);
            row->index = index;
            row->wholeDirectory = !apps && data->plan.candidates()[index].directory;
            if (row->wholeDirectory)
                row->setIcon(0, icon);
            row->size = size;
            row->preview = canPreview;
            row->selectable = enabled;
            row->setText(0, name);
            row->setText(1, bytes(size));
            row->setText(2, info);
            row->setToolTip(0, tooltip);
            row->setToolTip(2, info);
            if (enabled)
                row->setCheckState(0, selected[index] ? Qt::Checked : Qt::Unchecked);
            else
                row->setFlags(row->flags() & ~Qt::ItemIsUserCheckable);
            if (parent)
                parent->addChild(row);
            else
                top << row;
            for (auto ancestor = parent; ancestor; ancestor = static_cast<Row*>(ancestor->parent()))
                ancestor->size += size;
        };
        QStringList issues;
        auto collect = [&](const auto& list) {
            for (const auto& issue : list)
                issues << q(issue.path.native()) + "  ·  " + q(issue.error.message());
        };
        if (target) {
            collect(data->files.issues);
            const auto now = QDateTime::currentSecsSinceEpoch();
            fs::path base;
            if (!target->directories.empty())
                base = target->directories.front().parent_path();
            for (const auto& dir : target->directories) {
                while (!base.empty() && base != base.root_path()) {
                    const auto relative = dir.lexically_relative(base);
                    if (!relative.empty() && *relative.begin() != "..")
                        break;
                    base = base.parent_path();
                }
            }
            for (std::size_t i = 0; i < data->files.files.size(); ++i) {
                const auto& file = data->files.files[i];
                if (age->currentIndex() &&
                    age->currentIndex() != 1 + int(app_time_bucket(file.modified, now)))
                    continue;
                const auto date =
                    QDateTime::fromSecsSinceEpoch(file.modified).toString("yyyy-MM-dd HH:mm");
                auto note =
                    file.protected_file ? "  ·  " + q(preen::tr("app.files.protected")) : QString{};
                leaf(directory(file.path.lexically_relative(base).parent_path()),
                     q(file.path.filename().native()), date + note, file.allocated_bytes, i, file.path,
                     !file.protected_file, !file.protected_file && !target->running,
                     q(file.path.native()) + note);
            }
        } else if (apps) {
            for (std::size_t i = 0; i < data->apps.size(); ++i) {
                const auto& app = data->apps[i];
                for (const auto& plan : app.plans)
                    collect(plan.issues());
                QStringList paths;
                for (const auto& dir : app.directories)
                    paths << q(dir.native());
                const auto label =
                    app.label.empty()
                        ? q(preen::tr("app.kind." + std::string(app_data_kind_id(app.kind))))
                        : q(app.label);
                const auto status = app.running ? q(trf("app.running", app.app_name))
                                                : q(trf("app.locations", paths.size()));
                leaf(branch(app.app_id, q(app.app_name), nullptr), label, status, app.estimated_bytes, i,
                     {}, false, !app.running, paths.join('\n'));
            }
        } else {
            collect(data->plan.issues());
            const auto& items = data->plan.candidates();
            for (std::size_t i = 0; i < items.size(); ++i) {
                const auto& item = items[i];
                const auto path = root().path / item.relative_path;
                leaf(directory(item.relative_path.parent_path()),
                     q(item.relative_path.filename().native()), q(item.rule_label), item.estimated_bytes,
                     i, path, !item.directory, true, q(path.native()));
            }
        }
        for (auto& [key, row] : branches) {
            row->setText(1, bytes(row->size));
            row->setToolTip(0, apps && !target ? row->text(0) : q(key.native()));
        }
        tree->addTopLevelItems(top);
        if (apps && !target)
            tree->expandToDepth(0);
        errors->setVisible(!issues.empty());
        errors->setText(q(trf("app.issues", issues.size())));
        errors->setProperty("issues", issues.join('\n'));
        tree->setSortingEnabled(true);
        search();
        tree->setUpdatesEnabled(true);
    }

    // The checkbox reflects only matching, eligible descendants. A hidden selection
    // remains part of the explicit review but cannot change via a filtered group.
    static void sync(Row* row) {
        if (!row->available) {
            if (row->flags() & Qt::ItemIsUserCheckable) {
                row->setData(0, Qt::CheckStateRole, QVariant{});
                row->setFlags(row->flags() & ~Qt::ItemIsUserCheckable);
            }
            return;
        }
        if (!(row->flags() & Qt::ItemIsUserCheckable))
            row->setFlags(row->flags() | Qt::ItemIsUserCheckable);
        row->setCheckState(0, !row->marked                    ? Qt::Unchecked
                              : row->marked == row->available ? Qt::Checked
                                                              : Qt::PartiallyChecked);
    }

    bool match(Row* row, const QString& text, bool parentMatched) {
        const bool direct = parentMatched || row->text(0).contains(text, Qt::CaseInsensitive) ||
                            row->text(2).contains(text, Qt::CaseInsensitive) ||
                            row->toolTip(0).contains(text, Qt::CaseInsensitive);
        bool visible = false;
        if (row->folder) {
            row->marked = row->available = 0;
            for (int i = 0; i < row->childCount(); ++i) {
                auto child = static_cast<Row*>(row->child(i));
                if (!match(child, text, direct))
                    continue;
                visible = true;
                row->marked += child->marked;
                row->available += child->available;
            }
            sync(row);
            if (!filtering && !text.isEmpty())
                row->expandedBeforeSearch = row->isExpanded();
            if (!text.isEmpty() && visible)
                row->setExpanded(true);
            if (filtering && text.isEmpty())
                row->setExpanded(row->expandedBeforeSearch);
        } else {
            visible = direct;
            shown += visible;
            row->available = visible && row->selectable;
            row->marked = row->available && selected[*row->index];
        }
        if (row->isHidden() == visible)
            row->setHidden(!visible);
        return visible;
    }

    void search() {
        if (!data)
            return;
        QSignalBlocker block(tree);
        shown = 0;
        const auto text = filter->text();
        for (int i = 0; i < tree->topLevelItemCount(); ++i)
            match(static_cast<Row*>(tree->topLevelItem(i)), text, text.isEmpty());
        filtering = !text.isEmpty();
        if (tree->currentItem() && tree->currentItem()->isHidden()) {
            tree->setCurrentItem(nullptr);
            preview(nullptr);
        }
        updateSummary();
    }

    void mark(Row* row, bool checked) {
        if (row->isHidden() || !row->available)
            return;
        if (row->folder) {
            for (int i = 0; i < row->childCount(); ++i)
                mark(static_cast<Row*>(row->child(i)), checked);
        } else if (selected[*row->index] != checked) {
            selected[*row->index] = checked;
            selectedCount += checked ? 1 : -1;
            if (checked)
                selectedSize += row->size;
            else
                selectedSize -= row->size;
        }
        row->marked = checked ? row->available : 0;
        sync(row);
    }

    void updateSummary() {
        apply->setEnabled(selectedCount != 0);
        summary->setText(selected.empty() ? q(preen::tr(apps && !target ? "app.none" : "app.files.none"))
                         : target ? q(trf("app.files.summary", selected.size(), shown, selectedCount,
                                          format_bytes(selectedSize)))
                                  : q(trf("cleanup.selected", selectedCount, selected.size(),
                                          format_bytes(selectedSize))));
    }

    void browse() {
        auto row = static_cast<Row*>(tree->currentItem());
        if (!row || busy)
            return;
        if (row->preview && q(row->path.native()).toStdString() == row->path.native()) {
            openFile(this, q(row->path.native()));
        } else if (row->wholeDirectory) {
            QDialog dialog(this);
            dialog.setWindowTitle(t("Inspect folder · read only", "查看目录 · 只读"));
            dialog.resize(900, 620);
            auto layout = new QVBoxLayout(&dialog);
            auto explorer = gui::browser();
            layout->addWidget(explorer);
            gui::browse(explorer, q(row->path.native()));
            dialog.exec();
        } else if (!row->folder && apps && !target) {
            QDialog dialog(this);
            dialog.setWindowTitle(q(preen::tr("app.title")));
            dialog.resize(900, 620);
            auto layout = new QVBoxLayout(&dialog);
            auto child = new CachePage(true, data->apps[*row->index]);
            layout->addWidget(child);
            dialog.exec();
            if (dialog.result() == QDialog::Accepted)
                scan();
        }
    }

    void execute() {
        std::vector<std::size_t> indices;
        QStringList review;
        if (apps)
            review << q(preen::tr(target ? "app.files.confirm_warning" : "app.confirm_warning"));
        for (std::size_t i = 0; i < selected.size(); ++i) {
            if (!selected[i])
                continue;
            indices.push_back(i);
            if (target)
                review << q(data->files.files[i].path.native());
            else if (apps) {
                const auto& app = data->apps[i];
                review << q(app.app_name + " · " + app.label);
                for (const auto& dir : app.directories)
                    review << q(dir.native());
            } else {
                const auto& item = data->plan.candidates()[i];
                auto entry =
                    q((root().path / item.relative_path).native()) + "  ·  " + q(item.rule_label);
                for (const auto& keep : item.keep)
                    entry += t("  Keep ", "  保留 ") + q(keep);
                review << entry;
            }
        }
        const auto title = apps ? q(preen::tr(target ? "app.files.confirm" : "app.confirm"))
                                : t("Permanently delete selected cache?", "永久删除所选缓存？");
        if (indices.empty() || !confirm(this, title, summary->text() + "\n" + review.join('\n')))
            return;
        auto report = std::make_shared<QStringList>();
        run(
            [snapshot = data, item = target, isApp = apps, indices, report] {
                std::size_t success = 0;
                if (item) {
                    std::vector<AppFile> files;
                    for (auto i : indices)
                        files.push_back(snapshot->files.files[i]);
                    const auto result = trash_app_files(files, item->processes);
                    for (const auto& out : result.outcomes) {
                        const bool moved = out.state == LargeFileTrashState::moved;
                        success += moved;
                        const auto key = moved ? "app.files.moved"
                                         : out.state == LargeFileTrashState::skipped
                                             ? "app.files.skipped"
                                             : "app.files.failed";
                        *report << q(preen::tr(key)) + "  " + q(out.path.native()) +
                                       (out.error ? "  " + q(out.error.message()) : QString{});
                    }
                } else {
                    auto append = [&](const CleanupReport& results) {
                        for (const auto& out : results) {
                            const bool removed = out.state == CleanupState::removed;
                            success += removed;
                            const auto key = removed                              ? "cleanup.removed"
                                             : out.state == CleanupState::skipped ? "cleanup.skipped"
                                                                                  : "cleanup.failed";
                            *report << q(preen::tr(key)) + "  " + q(out.relative_path.native()) +
                                           (out.error ? "  " + q(out.error.message()) : QString{});
                        }
                    };
                    if (isApp) {
                        for (auto i : indices)
                            append(clean_app_data(snapshot->apps[i]));
                    } else
                        append(clean_user_cache(snapshot->plan, indices));
                }
                report->prepend(
                    q(trf(item ? "app.files.result" : "cleanup.result", success, report->size())));
            },
            [this, report] {
                QMessageBox box(this);
                box.setTextFormat(Qt::PlainText);
                box.setText(report->takeFirst());
                box.setDetailedText(report->join('\n'));
                box.exec();
                if (target)
                    static_cast<QDialog*>(window())->accept();
                else
                    scan();
            },
            false);
    }

  public:
    explicit CachePage(bool isApp, std::optional<AppDataTarget> item = {})
        : apps(isApp), target(std::move(item)) {
        auto layout = new QVBoxLayout(this);
        auto tools = new QHBoxLayout;
        layout->addLayout(tools);
        if (!apps) {
            roots = discover_cache_locations();
            for (const auto& source : roots) {
                location->addItem(q(source.path.filename().native()));
                location->setItemData(location->count() - 1, q(source.path.native()), Qt::ToolTipRole);
            }
        }
        location->setVisible(!apps);
        location->setMaximumWidth(300);
        tools->addWidget(location);
        age->addItem(q(preen::tr("app.files.bucket.all")));
        for (auto bucket : {AppTimeBucket::within_7_days, AppTimeBucket::within_1_month,
                            AppTimeBucket::within_6_months, AppTimeBucket::older})
            age->addItem(q(preen::tr("app.files.bucket." + std::string(app_time_bucket_id(bucket)))));
        tools->addWidget(age);
        age->setVisible(target.has_value());
        filter->setClearButtonEnabled(true);
        filter->setPlaceholderText(t("Filter by name or path", "按名称或路径筛选"));
        tools->addWidget(filter, 1);
        auto toggle = new QPushButton(t("Toggle all", "全选 / 清空"));
        auto refresh = new QPushButton(t("Refresh", "刷新"));
        tools->addWidget(toggle);
        tools->addWidget(refresh);
        tools->addWidget(cancel);
        cancel->hide();
        layout->addWidget(context);
        context->setTextFormat(Qt::PlainText);
        context->setWordWrap(true);
        tree->setHeaderLabels({t("Name", "名称"), t("Size", "大小"),
                               target ? t("Modified", "修改时间")
                               : apps ? t("Status", "状态")
                                      : t("Rule", "清理规则")});
        tree->setRootIsDecorated(true);
        tree->setUniformRowHeights(true);
        tree->header()->setStretchLastSection(false);
        tree->header()->setSectionResizeMode(0, QHeaderView::Stretch);
        tree->setColumnWidth(1, 100);
        tree->setColumnWidth(2, 152);
        tree->sortByColumn(target ? 2 : 1, Qt::DescendingOrder);
        auto split = new QSplitter;
        split->setHandleWidth(10);
        split->addWidget(tree);
        split->addWidget(pane);
        split->setSizes({520, 380});
        pane->hide();
        layout->addWidget(split, 1);
        detail->setTextFormat(Qt::PlainText);
        detail->setTextInteractionFlags(Qt::TextSelectableByMouse);
        detail->setWordWrap(true);
        detail->setMaximumHeight(120);
        layout->addWidget(detail);
        auto bottom = new QHBoxLayout;
        layout->addLayout(bottom);
        summary->setTextFormat(Qt::PlainText);
        summary->setWordWrap(true);
        bottom->addWidget(summary, 1);
        bottom->addWidget(errors);
        bottom->addWidget(open);
        open->setVisible(!target);
        apply->setText(target ? t("Move to trash", "移入回收站") : t("Review cleanup", "检查清理计划"));
        apply->setObjectName("primary");
        bottom->addWidget(apply);
        connect(location, &QComboBox::currentIndexChanged, this, [this] { scan(); });
        connect(age, &QComboBox::currentIndexChanged, this, [this] { render(); });
        connect(filter, &QLineEdit::textChanged, this, [this] { search(); });
        connect(refresh, &QPushButton::clicked, this, [this] { scan(); });
        connect(qApp, &QCoreApplication::aboutToQuit, this, [this] { stop.request_stop(); });
        connect(cancel, &QPushButton::clicked, this, [this] { stop.request_stop(); });
        connect(tree, &QTreeWidget::currentItemChanged, this,
                [this](QTreeWidgetItem* row) { preview(static_cast<Row*>(row)); });
        onFileActivation(tree, [this](QTreeWidgetItem* row) {
            tree->setCurrentItem(row);
            browse();
        });
        connect(open, &QPushButton::clicked, this, [this] { browse(); });
        connect(tree, &QTreeWidget::itemChanged, this, [this](QTreeWidgetItem* item) {
            QSignalBlocker block(tree);
            auto row = static_cast<Row*>(item);
            const int before = row->marked;
            mark(row, row->checkState(0) == Qt::Checked);
            const int change = row->marked - before;
            for (auto parent = static_cast<Row*>(row->parent()); parent;
                 parent = static_cast<Row*>(parent->parent())) {
                parent->marked += change;
                sync(parent);
            }
            updateSummary();
        });
        connect(toggle, &QPushButton::clicked, this, [this] {
            QSignalBlocker block(tree);
            bool check = false;
            for (int i = 0; i < tree->topLevelItemCount(); ++i) {
                auto row = static_cast<Row*>(tree->topLevelItem(i));
                check |= row->marked != row->available;
            }
            for (int i = 0; i < tree->topLevelItemCount(); ++i)
                mark(static_cast<Row*>(tree->topLevelItem(i)), check);
            updateSummary();
        });
        connect(errors, &QPushButton::clicked, this, [this] {
            QMessageBox box(this);
            box.setText(errors->text());
            box.setDetailedText(errors->property("issues").toString());
            box.exec();
        });
        connect(apply, &QPushButton::clicked, this, [this] { execute(); });
        controls = {location, age, filter, toggle, refresh, tree, errors};
        if (!apps && roots.empty()) {
            setEnabled(false);
            summary->setText(t("No cache locations", "未找到缓存位置"));
        } else {
            QTimer::singleShot(0, this, [this] {
                if (!busy && !data)
                    scan();
            });
        }
    }

    ~CachePage() override { stop.request_stop(); }

    void focus(const fs::path& path) {
        if (busy) {
            if (!data && root().path == path) {
                pending.reset();
                return;
            }
            pending = path;
            return;
        }
        for (std::size_t i = 0; i < roots.size(); ++i) {
            if (roots[i].path != path)
                continue;
            if (int(i) == location->currentIndex())
                scan();
            else
                location->setCurrentIndex(int(i));
            return;
        }
    }
};
} // namespace

QWidget* cache(bool apps) { return new CachePage(apps); }
void focusCache(QWidget* page, const fs::path& root) { static_cast<CachePage*>(page)->focus(root); }
} // namespace preen::gui
