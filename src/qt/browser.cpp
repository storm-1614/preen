#include "preview.hpp"
#include "preview.hpp"
#include "preen/scan.hpp"

namespace preen::gui {
namespace {
struct UsageRow : QTreeWidgetItem {
    using QTreeWidgetItem::QTreeWidgetItem;
    bool operator<(const QTreeWidgetItem& other) const override {
        if (treeWidget()->sortColumn() == 1)
            return data(1, Qt::UserRole).toULongLong() < other.data(1, Qt::UserRole).toULongLong();
        return QTreeWidgetItem::operator<(other);
    }
};
class Explorer final : public QWidget {
    QLineEdit* path = new QLineEdit;
    QLineEdit* search = new QLineEdit;
    QTreeWidget* list = new QTreeWidget;
    FilePane* pane = new FilePane;
    QLabel* summary = new QLabel;
    QPushButton* issues = new QPushButton(t("Read errors", "读取错误"));
    QPushButton* cancel = new QPushButton(t("Stop", "停止"));
    std::stop_source stop;
    QStringList errors;
    QString root;
    int pending = 0;
    QString totals;
    enum { Path = Qt::UserRole, Loaded, Directory };

    void filter() {
        auto pattern = search->text();
        if (!pattern.contains('*') && !pattern.contains('?'))
            pattern = "*" + pattern + "*";
        auto regex = QRegularExpression(QRegularExpression::wildcardToRegularExpression(pattern),
                                        QRegularExpression::CaseInsensitiveOption);
        // Search only the materialized branches, without starting disk scans.
        auto visit = [&](auto&& self, QTreeWidgetItem* parent, bool showAll) -> bool {
            bool visible = false;
            for (int i = 0; i < parent->childCount(); ++i) {
                auto row = parent->child(i);
                bool match = showAll || regex.match(row->text(0)).hasMatch();
                bool nested = self(self, row, match);
                row->setHidden(!match && !nested);
                if (!match && nested)
                    row->setExpanded(true);
                visible |= match || nested;
            }
            return visible;
        };
        visit(visit, list->invisibleRootItem(), search->text().isEmpty());
        if (list->currentItem() && list->currentItem()->isHidden())
            list->setCurrentItem(nullptr);
    }
    void preview(QTreeWidgetItem* item) {
        if (item && !item->isDisabled())
            pane->select(item->data(0, Path).toString(), item->text(1));
        else
            pane->select({});
    }

  public:
    Explorer() {
        auto layout = new QVBoxLayout(this);
        auto bar = new QHBoxLayout;
        layout->addLayout(bar);
        auto up = new QPushButton(t("Up", "上一级"));
        auto choose = new QPushButton(t("Choose folder", "选择目录"));
        auto refresh = new QPushButton(t("Scan", "扫描"));
        refresh->setObjectName("primary");
        bar->addWidget(up);
        bar->addWidget(path, 1);
        bar->addWidget(choose);
        bar->addWidget(refresh);
        bar->addWidget(cancel);
        search->setPlaceholderText(
            t("Search loaded folders by name or wildcard", "在已加载的目录中搜索名称或通配符"));
        search->setClearButtonEnabled(true);
        auto tools = new QHBoxLayout;
        tools->addWidget(search, 1);
        auto collapse = new QPushButton(t("Collapse all", "全部折叠"));
        tools->addWidget(collapse);
        connect(collapse, &QPushButton::clicked, list, &QTreeWidget::collapseAll);
        layout->addLayout(tools);
        auto split = new QSplitter;
        list->setRootIsDecorated(true);
        list->setUniformRowHeights(true);
        list->setExpandsOnDoubleClick(false);
        list->setHeaderLabels({t("Name", "名称"), t("Allocated", "实际占用"), t("Type", "类型")});
        list->header()->setSectionResizeMode(0, QHeaderView::Stretch);
        split->addWidget(list);
        split->addWidget(pane);
        split->setHandleWidth(10);
        split->setChildrenCollapsible(false);
        split->setSizes({480, 400});
        list->setColumnWidth(1, 104);
        list->header()->setStretchLastSection(false);
        list->setColumnWidth(2, 80);
        auto show = new QPushButton(t("Preview", "预览"));
        show->setCheckable(true);
        show->setChecked(true);
        tools->addWidget(show);
        connect(show, &QPushButton::toggled, pane, &QWidget::setVisible);
        layout->addWidget(split, 1);
        auto bottom = new QHBoxLayout;
        bottom->addWidget(summary, 1);
        bottom->addWidget(issues);
        layout->addLayout(bottom);
        connect(search, &QLineEdit::textChanged, this, &Explorer::filter);
        connect(up, &QPushButton::clicked, this, [this] { load(QFileInfo(root).absolutePath()); });
        connect(choose, &QPushButton::clicked, this, [this] {
            auto folder = QFileDialog::getExistingDirectory(this, {}, root);
            if (!folder.isEmpty())
                load(folder);
        });
        connect(refresh, &QPushButton::clicked, this, [this] { load(path->text()); });
        connect(path, &QLineEdit::returnPressed, refresh, &QPushButton::click);
        connect(cancel, &QPushButton::clicked, this, [this] { stop.request_stop(); });
        connect(list, &QTreeWidget::currentItemChanged, this, &Explorer::preview);
        onFileActivation(list, [this](QTreeWidgetItem* row) {
            if (row->data(0, Directory).toBool())
                row->setExpanded(!row->isExpanded());
            else if (!row->isDisabled())
                openFile(this, row->data(0, Path).toString());
        });
        connect(list, &QTreeWidget::itemExpanded, this, [this](QTreeWidgetItem* row) {
            if (!row->data(0, Directory).toBool() || row->data(0, Loaded).toBool())
                return;
            row->setData(0, Loaded, true);
            row->setText(2, t("Loading…", "加载中…"));
            scan(row, row->data(0, Path).toString());
        });
        connect(issues, &QPushButton::clicked, this, [this] {
            QDialog dialog(this);
            auto layout = new QVBoxLayout(&dialog);
            auto text = new QPlainTextEdit(errors.join('\n'));
            text->setReadOnly(true);
            layout->addWidget(text);
            dialog.resize(640, 380);
            dialog.exec();
        });
        list->sortByColumn(1, Qt::DescendingOrder);
        connect(qApp, &QCoreApplication::aboutToQuit, this, [this] { stop.request_stop(); });
        path->setText(QDir::homePath());
        root = path->text();
        cancel->hide();
        issues->hide();
    }
    ~Explorer() { stop.request_stop(); }
    void load(QString folder) {
        stop.request_stop();
        stop = std::stop_source{};
        root = QDir(folder).absolutePath();
        path->setText(root);
        list->clear();
        search->clear();
        errors.clear();
        issues->hide();
        pending = 0;
        totals.clear();
        scan(nullptr, root);
    }

  private:
    void scan(QTreeWidgetItem* parent, QString folder) {
        // Refresh replaces the stop source before clearing the tree. Completion
        // callbacks from older generations must never touch their saved row.
        if (pending == 0 && stop.stop_requested())
            stop = {};
        ++pending;
        cancel->show();
        summary->setText(t("Scanning…", "正在扫描…"));
        auto watcher = new QFutureWatcher<ScanResult>(this);
        auto token = stop.get_token();
        auto progress = std::make_shared<std::atomic_uint64_t>(0);
        auto timer = new QTimer(watcher);
        connect(timer, &QTimer::timeout, this, [=, this] {
            if (!token.stop_requested() && pending == 1)
                summary->setText(t("Scanning · %1 entries", "正在扫描 · %1 项").arg(progress->load()));
        });
        timer->start(200);
        connect(watcher, &QFutureWatcher<ScanResult>::finished, this, [=, this] {
            timer->stop();
            watcher->deleteLater();
            if (token != stop.get_token())
                return;
            if (--pending == 0)
                cancel->hide();
            ScanResult data;
            try {
                data = watcher->future().takeResult();
            } catch (const std::exception& error) {
                errors << folder + "  " + q(error.what());
                issues->show();
                data.cancelled = true;
            }
            if (data.cancelled || token.stop_requested()) {
                if (parent) {
                    parent->setData(0, Loaded, false);
                    parent->setText(2, t("Folder", "目录"));
                    parent->setExpanded(false);
                }
                if (!pending)
                    summary->setText(t("Cancelled", "已取消"));
                return;
            }
            for (auto& issue : data.issues)
                errors << q(issue.path.native()) + "  " + q(issue.error.message());
            issues->setVisible(!errors.empty());
            if (parent) {
                parent->setText(2, t("%1 entries", "%1 项").arg(data.entries.size()));
                parent->setChildIndicatorPolicy(QTreeWidgetItem::DontShowIndicatorWhenChildless);
            }
            list->setSortingEnabled(false);
            for (auto& entry : data.entries) {
                auto name = q(entry.name.native());
                auto full = QDir(folder).filePath(name);
                QFileInfo info(full);
                auto type = info.isSymLink() ? t("Link", "链接")
                            : info.isDir()   ? t("Folder", "目录")
                                             : t("File", "文件");
                auto row = new UsageRow(parent ? parent : list->invisibleRootItem(),
                                        {name, bytes(entry.allocated_bytes), type});
                bool dir =
                    !info.isSymLink() && info.isDir() && name.toStdString() == entry.name.native();
                row->setToolTip(0, full);
                row->setData(0, Directory, dir);
                row->setIcon(0, style()->standardIcon(dir ? QStyle::SP_DirIcon : QStyle::SP_FileIcon));
                if (dir)
                    row->setChildIndicatorPolicy(QTreeWidgetItem::ShowIndicator);
                row->setData(1, Qt::UserRole, qulonglong(entry.allocated_bytes));
                row->setData(0, Qt::UserRole, full);
                if (name.toStdString() != entry.name.native())
                    row->setDisabled(true);
            }
            list->setSortingEnabled(true);
            if (!parent)
                totals = t("%1 entries · %2 allocated · read only", "%1 项 · 占用 %2 · 只读")
                             .arg(data.entries.size())
                             .arg(bytes(data.allocated_bytes));
            summary->setText(pending ? t("Loading %1 folders…", "正在加载 %1 个目录…").arg(pending)
                                     : totals);
            filter();
        });
        watcher->setFuture(QtConcurrent::run([folder = folder.toStdString(), token, progress] {
            return scan_directory(folder, {token, [progress](auto count) { progress->store(count); }});
        }));
    }
};
} // namespace
QWidget* browser() { return new Explorer; }
void browse(QWidget* page, QString path) { static_cast<Explorer*>(page)->load(path); }
} // namespace preen::gui
