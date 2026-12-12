#include "preview.hpp"
#include <map>
#include "preen/disk_sources.hpp"
#include "preen/large_files.hpp"
#include "preen/trash.hpp"
#include "../tui/trash_filter.hpp"

namespace preen::gui {
namespace {
namespace fs = std::filesystem;
using Indices = std::vector<std::size_t>;

QString pathText(const fs::path& path) {
    auto text = q(path.native());
    return text.replace('\n', "\\n").replace('\r', "\\r").replace('\t', "\\t");
}

void report(QWidget* owner, QString title, const QStringList& lines) {
    QDialog dialog(owner);
    dialog.setWindowTitle(title);
    auto layout = new QVBoxLayout(&dialog);
    auto text = new QPlainTextEdit(lines.join('\n'));
    text->setReadOnly(true);
    layout->addWidget(text);
    auto close = new QDialogButtonBox(QDialogButtonBox::Close);
    QObject::connect(close, &QDialogButtonBox::rejected, &dialog, &QDialog::reject);
    layout->addWidget(close);
    dialog.resize(660, 360);
    dialog.exec();
}

struct FileScan {
    LargeFileResult result;
    std::error_code error;
};

FileScan scan(const fs::path& root, bool refresh, std::stop_token stop,
              const std::shared_ptr<std::atomic_uint64_t>& visited) {
    LargeFileIndex index;
    LargeFileOptions options;
    options.filter.min_bytes = large_file_index_floor;
    options.filter.max_results = 0;
    auto relative = index.database().lexically_relative(root);
    if (!relative.empty() && *relative.begin() != "..")
        options.filter.exclude_globs.push_back(relative.native() + "*");
    if (!refresh) {
        if (auto cached = index.load(root, options.filter))
            return {std::move(*cached), {}};
    }
    options.stop = stop;
    options.on_progress = [visited](auto n) { visited->store(n); };
    FileScan data{find_large_files(root, options), {}};
    if (!data.result.cancelled && index.save(root, data.result, data.error))
        data.result.indexed_at = std::time(nullptr);
    return data;
}

class FilesPage final : public QWidget {
    bool trash;
    FilePane* pane = nullptr;
    fs::path home = QDir::homePath().toStdString();
    std::vector<TrashRoot> roots;
    TrashPlan plan;
    FileScan source;
    LargeFileResult matches;
    std::stop_source stop;
    QComboBox* scope = new QComboBox;
    QLineEdit* search = new QLineEdit;
    QTreeWidget* list = new QTreeWidget;
    std::vector<QTreeWidgetItem*> leaves;
    QLabel* status = new QLabel;
    QPushButton* refresh = new QPushButton(t("Refresh", "刷新"));
    QPushButton* cancel = new QPushButton(t("Cancel", "取消"));
    QPushButton* issues = new QPushButton(t("Scan issues", "扫描问题"));
    QWidget* actions = new QWidget;
    QTimer progress;
    bool shown = false;
    QString summary;

    template <class Work, class Done> void run(Work work, Done done) {
        using Result = std::invoke_result_t<Work>;
        auto watcher = new QFutureWatcher<Result>(this);
        for (auto widget : {actions, static_cast<QWidget*>(refresh), static_cast<QWidget*>(scope),
                            static_cast<QWidget*>(search), static_cast<QWidget*>(list)})
            widget->setEnabled(false);
        status->setText(t("Working…", "正在处理…"));
        connect(watcher, &QFutureWatcher<Result>::finished, this, [this, watcher, done] {
            watcher->deleteLater();
            progress.stop();
            cancel->hide();
            actions->setEnabled(true);
            search->setEnabled(true);
            scope->setEnabled(true);
            refresh->setEnabled(true);
            list->setEnabled(true);
            try {
                done(watcher->future().takeResult());
            } catch (const std::exception& e) {
                status->setText(q(e.what()));
            }
        });
        watcher->setFuture(QtConcurrent::run(std::move(work)));
    }

    void reload(bool force) {
        if (pane) {
            pane->select({});
            pane->hide();
        }
        leaves.clear();
        list->clear();
        if (trash) {
            auto current = scope->currentData();
            roots = discover_trash_roots();
            QSignalBlocker block(scope);
            scope->clear();
            for (const auto& location : roots) {
                auto name = location.home ? t("Home trash", "主目录回收站") : pathText(location.mount);
                scope->addItem(name, pathText(location.root));
                scope->setItemData(scope->count() - 1, pathText(location.root), Qt::ToolTipRole);
            }
            scope->setCurrentIndex(std::max(0, scope->findData(current)));
            plan = {};
            scope->setPlaceholderText(t("No trash locations", "未发现回收站"));
            if (roots.empty()) {
                fill();
                return;
            }
            run([root = roots[scope->currentIndex()].root] { return preview_trash(root); },
                [this](TrashPlan result) {
                    plan = std::move(result);
                    fill();
                });
        } else {
            stop = {};
            cancel->show();
            auto visited = std::make_shared<std::atomic_uint64_t>(0);
            progress.disconnect(this);
            connect(&progress, &QTimer::timeout, this,
                    [this, visited] { status->setText(q(trf("large.progress", visited->load()))); });
            progress.start(150);
            run([root = home, force, token = stop.get_token(),
                 visited] { return scan(root, force, token, visited); },
                [this](FileScan data) {
                    const bool cancelled = data.result.cancelled;
                    if (!cancelled)
                        source = std::move(data);
                    fill();
                    if (cancelled)
                        status->setText(t("Scan cancelled", "已取消扫描"));
                });
        }
    }

    const std::vector<ScanIssue>& errors() const { return trash ? plan.issues() : source.result.issues; }

    Indices checked() const {
        Indices result;
        for (auto row : leaves) {
            if (row->checkState(0) == Qt::Checked)
                result.push_back(row->data(0, Qt::UserRole).toULongLong());
        }
        return result;
    }

    std::uint64_t sizeOf(std::size_t id) const {
        return trash ? plan.items()[id].allocated_bytes : matches.files[id].allocated_bytes;
    }

    void updateStatus() {
        auto ids = checked();
        std::uint64_t total = 0;
        for (auto id : ids)
            total += sizeOf(id);
        status->setText(ids.empty() ? summary
                                    : q(trf("large.selected", ids.size(), format_bytes(total))));
    }

    void fill() {
        QSignalBlocker block(list);
        if (pane) {
            pane->select({});
            pane->hide();
        }
        leaves.clear();
        list->clear();
        struct Folder {
            QTreeWidgetItem* row = nullptr;
            std::uint64_t size = 0;
        };
        std::map<fs::path, Folder> folders;
        const auto folderIcon = style()->standardIcon(QStyle::SP_DirIcon);
        const auto fileIcon = style()->standardIcon(QStyle::SP_FileIcon);
        auto add = [&](std::size_t id, const fs::path& full, QString date) {
            // Keep absolute paths outside HOME under a separate "/" branch.
            auto relative = full.lexically_relative(home);
            const bool inHome = !relative.empty() && *relative.begin() != ".." && relative != ".";
            const auto& display = inHome ? relative : full;
            auto parent = list->invisibleRootItem();
            fs::path prefix;
            for (const auto& part : display.parent_path()) {
                prefix /= part;
                auto& folder = folders[prefix];
                if (!folder.row) {
                    folder.row = new QTreeWidgetItem(parent, {pathText(part)});
                    folder.row->setFlags(folder.row->flags() | Qt::ItemIsAutoTristate |
                                         Qt::ItemIsUserCheckable);
                    folder.row->setCheckState(0, Qt::Unchecked);
                    folder.row->setIcon(0, folderIcon);
                    folder.row->setToolTip(0, pathText(inHome ? home / prefix : prefix));
                }
                folder.size += sizeOf(id);
                parent = folder.row;
            }
            auto row =
                new QTreeWidgetItem(parent, {pathText(display.filename()), bytes(sizeOf(id)), date});
            row->setIcon(0, fileIcon);
            row->setToolTip(0, pathText(full));
            row->setData(0, Qt::UserRole, qulonglong(id));
            row->setCheckState(0, Qt::Unchecked);
            leaves.push_back(row);
        };
        auto query = search->text().toStdString();
        if (trash) {
            for (auto id : ui::filtered(plan, query)) {
                const auto& item = plan.items()[id];
                add(id, item.original, q(item.deletion_date));
            }
            summary = t("%1 items", "%1 项").arg(leaves.size());
        } else {
            LargeFileFilter filter;
            filter.min_bytes = scope->currentData().toULongLong() * 1024 * 1024;
            if (!query.empty())
                filter.include_globs = {
                    query.find_first_of("*?") == std::string::npos ? "*" + query + "*" : query};
            matches = filter_large_files(source.result, filter);
            for (std::size_t id = 0; id < matches.files.size(); ++id) {
                const auto& file = matches.files[id];
                add(id, file.path,
                    QDateTime::fromSecsSinceEpoch(file.modified_seconds).toString("yyyy-MM-dd HH:mm"));
            }
            summary = t("Showing %1 of %2", "显示 %1 / %2 项")
                          .arg(matches.files.size())
                          .arg(matches.matched_files);
            if (matches.indexed_at)
                summary +=
                    "   ·   " + t("Indexed ", "索引时间 ") +
                    QDateTime::fromSecsSinceEpoch(matches.indexed_at).toString("yyyy-MM-dd HH:mm");
            if (source.error)
                summary += "   ·   " + q(trf("large.index_save_failed"));
        }
        for (const auto& [path, folder] : folders)
            folder.row->setText(1, bytes(folder.size));
        if (!query.empty())
            list->expandAll();
        issues->setText(t("Issues (%1)", "扫描问题 (%1)").arg(errors().size()));
        issues->setEnabled(!errors().empty());
        updateStatus();
    }

    void apply(Indices ids, TrashAction action, QString title) {
        if (ids.empty()) {
            status->setText(t("No items selected or matched", "未选择或未匹配到项目"));
            return;
        }
        QStringList lines;
        std::uint64_t total = 0;
        for (auto id : ids) {
            total += sizeOf(id);
            auto name =
                trash ? pathText(plan.items()[id].name) + "   ·   " + pathText(plan.items()[id].original)
                      : pathText(matches.files[id].path);
            lines << bytes(sizeOf(id)) + "   " + name;
        }
        lines.prepend(t("%1 items · %2", "%1 项 · %2").arg(ids.size()).arg(bytes(total)));
        if (trash)
            lines.prepend(scope->currentData().toString());
        else
            lines.prepend(
                t("Space remains in use until the trash is emptied.", "清空回收站后才会释放空间。"));
        if (!confirm(this, title, lines.join('\n')))
            return;
        if (trash) {
            run([snapshot = plan, ids, action] { return apply_trash(snapshot, action, ids); },
                [this, title, action](std::vector<TrashOutcome> results) {
                    QStringList lines;
                    for (const auto& item : results) {
                        auto label = item.error ? (item.changed ? "trash.partial" : "cleanup.failed")
                                     : action == TrashAction::restore ? "trash.restored"
                                                                      : "cleanup.removed";
                        lines << q(preen::tr(label)) + "   " + pathText(item.name);
                        if (item.error)
                            lines << q(item.error.message());
                        if (!item.retained_path.empty())
                            lines << q(trf("trash.retained", item.retained_path.native()));
                    }
                    report(this, title, lines);
                    reload(true);
                });
        } else {
            std::vector<LargeFile> files;
            for (auto id : ids)
                files.push_back(matches.files[id]);
            run([root = home, files] { return trash_large_files(root, files); },
                [this, title, ids](LargeFileTrashResult result) {
                    QStringList lines;
                    std::vector<fs::path> moved;
                    for (std::size_t i = 0; i < result.outcomes.size(); ++i) {
                        const auto& item = result.outcomes[i];
                        const bool ok = item.state == LargeFileTrashState::moved;
                        if (ok)
                            moved.push_back(matches.files[ids[i]].relative_path);
                        auto label = ok                                           ? "large.moved"
                                     : item.state == LargeFileTrashState::skipped ? "cleanup.skipped"
                                                                                  : "cleanup.failed";
                        lines << q(preen::tr(label)) + "   " + pathText(item.path);
                        if (item.error)
                            lines << q(item.error.message());
                    }
                    std::error_code error;
                    if (!moved.empty() && !LargeFileIndex{}.remove(home, moved, error))
                        lines << q(error.message());
                    std::erase_if(source.result.files, [&](const auto& file) {
                        return std::ranges::find(moved, file.relative_path) != moved.end();
                    });
                    fill();
                    report(this, title, lines);
                });
        }
    }

  public:
    explicit FilesPage(bool isTrash) : trash(isTrash) {
        auto layout = new QVBoxLayout(this);
        layout->setContentsMargins(0, 0, 0, 0);
        auto tools = new QHBoxLayout;
        layout->addLayout(tools);
        search->setClearButtonEnabled(true);
        search->setPlaceholderText(trash ? t("Name or original path", "名称或原始路径")
                                         : t("Path or glob, e.g. *.iso", "路径或通配符，如 *.iso"));
        tools->addWidget(search, 1);
        if (!trash) {
            for (int size : {16, 32, 64, 128, 256, 512, 1024, 4096})
                scope->addItem(QString("≥ %1 MiB").arg(size), size);
            scope->setCurrentIndex(2);
            search->setToolTip(pathText(home));
        }
        scope->setMinimumContentsLength(trash ? 18 : 10);
        scope->setSizeAdjustPolicy(QComboBox::AdjustToMinimumContentsLengthWithIcon);
        tools->addWidget(scope, trash ? 1 : 0);
        tools->addWidget(refresh);
        tools->addWidget(cancel);
        cancel->hide();
        list->setHeaderLabels({trash ? t("Original name", "原始名称") : t("Name", "名称"),
                               t("On disk", "占用空间"),
                               trash ? t("Deleted", "删除时间") : t("Modified", "修改时间")});
        list->setRootIsDecorated(true);
        list->setExpandsOnDoubleClick(false);
        list->setUniformRowHeights(true);
        list->setTextElideMode(Qt::ElideMiddle);
        list->header()->setStretchLastSection(false);
        list->header()->setSectionResizeMode(0, QHeaderView::Stretch);
        list->header()->setSectionResizeMode(1, QHeaderView::ResizeToContents);
        list->header()->setSectionResizeMode(2, QHeaderView::ResizeToContents);
        if (trash)
            layout->addWidget(list, 1);
        else {
            auto split = new QSplitter;
            split->setHandleWidth(10);
            split->addWidget(list);
            pane = new FilePane;
            split->addWidget(pane);
            split->setSizes({520, 380});
            pane->hide();
            layout->addWidget(split, 1);
            connect(list, &QTreeWidget::currentItemChanged, this, [this](QTreeWidgetItem* row) {
                auto index = row ? row->data(0, Qt::UserRole) : QVariant{};
                if (index.isValid() && index.toULongLong() < matches.files.size()) {
                    auto& path = matches.files[index.toULongLong()].path;
                    if (q(path.native()).toStdString() == path.native()) {
                        pane->show();
                        pane->select(q(path.native()), row->text(1));
                        return;
                    }
                }
                pane->select({});
                pane->hide();
            });
        }
        status->setTextFormat(Qt::PlainText);
        status->setWordWrap(true);
        layout->addWidget(status);
        layout->addWidget(actions);
        auto bar = new QHBoxLayout(actions);
        bar->setContentsMargins(0, 0, 0, 0);
        auto button = [this, bar](QString label, auto fn) {
            auto b = new QPushButton(label);
            connect(b, &QPushButton::clicked, this, fn);
            bar->addWidget(b);
            return b;
        };
        button(t("Toggle all", "全选 / 取消"), [this] {
            bool all = checked().size() == leaves.size();
            QSignalBlocker block(list);
            for (int i = 0; i < list->topLevelItemCount(); ++i)
                list->topLevelItem(i)->setCheckState(0, all ? Qt::Unchecked : Qt::Checked);
            updateStatus();
        });
        bar->addWidget(issues);
        bar->addStretch();
        if (trash) {
            button(t("Empty trash", "清空回收站"), [this] {
                apply(ui::filtered(plan, {}), TrashAction::erase,
                      t("Permanently delete all items at this location, ignoring search?",
                        "永久删除当前位置的所有项目？搜索条件不生效。"));
            });
            button(t("By age…", "按时间删除…"), [this] {
                bool ok = false;
                auto days = QInputDialog::getInt(this, t("Delete by age", "按时间删除"),
                                                 t("Older than (days)", "删除超过以下天数的项目"), 30, 0,
                                                 999999, 1, &ok);
                if (ok)
                    apply(trash_older_than(plan, days), TrashAction::erase,
                          t("Delete items older than %1 days, ignoring search?",
                            "永久删除超过 %1 天的项目？搜索条件不生效。")
                              .arg(days));
            });
            button(t("Restore", "还原"), [this] {
                apply(checked(), TrashAction::restore, t("Restore selected items?", "还原选中项目？"));
            });
        }
        button(trash ? t("Delete permanently", "永久删除") : t("Move to trash", "移至回收站"), [this] {
            apply(checked(), TrashAction::erase,
                  trash ? t("Permanently delete selected items?", "永久删除选中项目？")
                        : t("Move selected files to trash?", "移至回收站？"));
        })->setObjectName("primary");
        connect(issues, &QPushButton::clicked, this, [this] {
            QStringList lines;
            for (const auto& item : errors())
                lines << pathText(item.path) + "   " + q(item.error.message());
            report(this, issues->text(), lines);
        });
        onFileActivation(list, [this](QTreeWidgetItem* row) {
            if (!row->data(0, Qt::UserRole).isValid()) {
                row->setExpanded(!row->isExpanded());
                return;
            }
            auto id = row->data(0, Qt::UserRole).toULongLong();
            QStringList lines;
            if (trash) {
                const auto& item = plan.items()[id];
                lines << pathText(item.name) << pathText(item.original);
            } else {
                const auto& file = matches.files[id];
                if (q(file.path.native()).toStdString() == file.path.native()) {
                    openFile(this, q(file.path.native()));
                    return;
                }
                lines << pathText(file.path);
            }
            lines << list->headerItem()->text(1) + "  " + row->text(1)
                  << list->headerItem()->text(2) + "  " + row->text(2);
            report(this, t("Details", "详细信息"), lines);
        });
        // Selecting one folder emits a signal per descendant. Recalculate once.
        auto selectionTimer = new QTimer(this);
        selectionTimer->setSingleShot(true);
        connect(selectionTimer, &QTimer::timeout, this, [this] {
            if (list->isEnabled())
                updateStatus();
        });
        connect(list, &QTreeWidget::itemChanged, this, [selectionTimer] { selectionTimer->start(0); });
        connect(refresh, &QPushButton::clicked, this, [this] { reload(true); });
        connect(cancel, &QPushButton::clicked, this, [this] { stop.request_stop(); });
        connect(search, &QLineEdit::textChanged, this, [this] { fill(); });
        connect(scope, &QComboBox::currentIndexChanged, this, [this] {
            if (trash)
                reload(true);
            else
                fill();
        });
        connect(qApp, &QCoreApplication::aboutToQuit, this, [this] { stop.request_stop(); });
        reload(false);
    }

    void showEvent(QShowEvent* event) override {
        QWidget::showEvent(event);
        // A move on the large-file page may have created a new trash root.
        if (trash && shown && refresh->isEnabled())
            reload(true);
        shown = true;
    }

    ~FilesPage() override { stop.request_stop(); }
};
} // namespace

QWidget* files(bool trash) { return new FilesPage(trash); }
} // namespace preen::gui
