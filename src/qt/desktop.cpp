#include "ui.hpp"
#include "preen/about.hpp"
#include "preen/disk_sources.hpp"
#include "preen/settings.hpp"

namespace preen::gui {
void applyTheme(QString theme) {
    static const auto system = qApp->palette();
    bool dark = theme == "dark" || (theme == "auto" && system.window().color().lightness() < 128);
    QColor bg(dark ? "#161e2c" : "#f3f6fb"), panel(dark ? "#202b3c" : "#ffffff"),
        ink(dark ? "#ecf3ff" : "#192941"), line(dark ? "#364358" : "#dfe6f0"),
        accent(theme == "mono" ? "#515151" : "#1666d9"), tint(dark ? "#304664" : "#e4efff");
    auto palette = system;
    palette.setColor(QPalette::Window, bg);
    palette.setColor(QPalette::Button, panel);
    palette.setColor(QPalette::Base, panel);
    palette.setColor(QPalette::AlternateBase, bg);
    palette.setColor(QPalette::Highlight, accent);
    palette.setColor(QPalette::HighlightedText, Qt::white);
    for (auto role : {QPalette::Text, QPalette::ButtonText, QPalette::WindowText}) {
        palette.setColor(role, ink);
        palette.setColor(QPalette::Disabled, role, QColor("#8492a7"));
    }
    qApp->setPalette(palette);
    qApp->setStyleSheet(QString(R"(
        QWidget {font-size:14px}
        QFrame#filePane {background:%1;border:1px solid %2;border-radius:12px}
        QFrame#filePane QScrollArea, QFrame#filePane QScrollArea QWidget {background:%1}
        QFrame#filePane QPlainTextEdit {border-radius:6px;font-size:13px}
        QFrame#filePane QTabBar::tab {padding:7px 12px;background:transparent;border-bottom:2px solid transparent}
        QFrame#filePane QTabBar::tab:selected {border-bottom-color:#428df5;font-weight:600}
        QFrame#filePane QTabBar::tab:hover {background:%3}
        QLabel#fileTitle {font-size:17px;font-weight:600}
        QLabel#muted {font-size:13px;color:%7}
        QSplitter::handle {background:transparent}
        QFrame#rail {background:%1;border-right:1px solid %2}
        QLabel#brand, QLabel#heading {font-size:25px;font-weight:700}
        QPushButton,QComboBox,QLineEdit,QSpinBox {background:%1;border:1px solid %2;border-radius:7px;padding:7px 11px}
        QPushButton:hover,QPushButton:focus,QLineEdit:focus {border-color:%4}
        QPushButton#nav {text-align:left;padding:10px;border:0}
        QPushButton#nav:hover,QPushButton#nav:checked {background:%3}
        QPushButton#nav:checked {font-weight:600;border-left:3px solid %4}
        QPushButton#primary:enabled,QPushButton#openFile:enabled {background:%4;color:white;border-color:%4;font-weight:600}
        QPushButton#primary:hover,QPushButton#openFile:hover {background:#1255af}
        QPushButton#danger {background:#c13644;color:white}
        QAbstractItemView,QPlainTextEdit,QTextEdit {background:%1;border:1px solid %2;border-radius:10px;outline:0}
        QHeaderView::section {padding:9px;background:%1;border:0;border-bottom:1px solid %2;font-weight:600}
        QTreeView::item,QListView::item {min-height:32px;padding:2px}
        QTreeView::item:hover:!selected {background:%3}
        QFrame#hero {border-radius:17px;background:qlineargradient(x1:0,y1:0,x2:1,y2:1,stop:0 %5,stop:1 %6)}
        QFrame#hero QLabel {color:white}
        QFrame#hero QPushButton {background:white;color:#17437d;padding:10px 20px;font-weight:600}
    )")
                            .arg(panel.name(), line.name(), tint.name(), accent.name(),
                                 theme == "mono" ? "#333333" : "#1747ac",
                                 theme == "mono" ? "#666666" : "#078eaa", dark ? "#acbdd4" : "#556984"));
}

namespace {
class Gauge final : public QWidget {
  public:
    int percent = 0;
    Gauge() { setFixedSize(138, 138); }
    void paintEvent(QPaintEvent*) override {
        QPainter p(this);
        p.setRenderHint(QPainter::Antialiasing);
        auto rect = this->rect().adjusted(12, 12, -12, -12);
        p.setPen(QPen(QColor(255, 255, 255, 48), 11));
        p.drawEllipse(rect);
        p.setPen(QPen(QColor("#70f5d5"), 11, Qt::SolidLine, Qt::RoundCap));
        p.drawArc(rect, 90 * 16, -percent * 360 * 16 / 100);
        p.setPen(Qt::white);
        QFont f = font();
        f.setPixelSize(27);
        f.setBold(true);
        p.setFont(f);
        p.drawText(rect, Qt::AlignCenter, QString::number(percent) + "%");
    }
};

class Overview final : public QWidget {
    QTreeWidget* table = new QTreeWidget;
    QLabel* detail = new QLabel;
    QLabel* note = new QLabel;
    Gauge* gauge = new Gauge;
    QPushButton* scan = new QPushButton;
    std::stop_source stop;
    bool running = false;
    Navigate open;
    QFuture<void> work;
    QMap<int, QTreeWidgetItem*> sections;
    std::uint64_t largest = 1;
    void refresh() {
        if (running) {
            stop.request_stop();
            scan->setEnabled(false);
            return;
        }
        QStorageInfo disk(QDir::homePath());
        auto total = disk.bytesTotal(), free = disk.bytesAvailable();
        gauge->percent = total > 0 ? qRound(100.0 * (total - free) / total) : 0;
        gauge->update();
        detail->setText(
            total > 0 ? t("%1 available of %2", "可用 %1，共 %2").arg(bytes(free), bytes(total)) : "—");
        sections.clear();
        table->clear();
        largest = 1;
        stop = std::stop_source{};
        running = true;
        scan->setText(t("Stop scan", "停止扫描"));
        note->setText(t("Measuring disk usage…", "正在统计磁盘占用…"));
        auto watcher = new QFutureWatcher<void>(this);
        connect(watcher, &QFutureWatcher<void>::finished, this, [this, watcher] {
            running = false;
            scan->setEnabled(true);
            scan->setText(t("Scan again", "重新扫描"));
            note->setText(stop.stop_requested()
                              ? t("Scan stopped", "扫描已停止")
                              : t("Usage includes non-removable files. * Partial scan",
                                  "占用空间包含无法清理的文件。* 表示部分路径无法读取"));
            try {
                watcher->future().waitForFinished();
            } catch (const std::exception& e) {
                note->setText(q(e.what()));
            }
            watcher->deleteLater();
        });
        work = QtConcurrent::run([this, token = stop.get_token()] {
            for (auto& source : discover_disk_sources()) {
                auto usage = measure_disk_source(source, token);
                if (token.stop_requested())
                    break;
                QMetaObject::invokeMethod(
                    this, [this, source, usage] { add(source, usage); }, Qt::QueuedConnection);
            }
        });
        watcher->setFuture(work);
    }
    void addMeter(QTreeWidgetItem* item) {
        auto meter = new QProgressBar;
        meter->setTextVisible(false);
        meter->setFixedHeight(7);
        meter->setRange(0, 1000);
        meter->setStyleSheet("QProgressBar{border:0;background:rgba(128,150,185,35);border-radius:3px}"
                             "QProgressBar::chunk{border-radius:3px;background:#249fcd}");
        auto track = new QWidget;
        auto slot = new QHBoxLayout(track);
        slot->setContentsMargins(6, 0, 6, 0);
        slot->addWidget(meter);
        table->setItemWidget(item, 3, track);
    }
    void add(const DiskSource& source, DiskSourceUsage usage) {
        int id = Browser;
        auto label = q(source.label);
        switch (source.category) {
        case DiskCategory::application_cache:
            id = Cache;
            break;
        case DiskCategory::system_cache:
            id = System;
            break;
        case DiskCategory::package_cache:
            id = Packages;
            label = t("Package cache", "软件包缓存");
            break;
        case DiskCategory::system_logs:
            id = Logs;
            label = t("System logs", "系统日志");
            break;
        case DiskCategory::trash:
            id = Trash;
            label = t("Trash", "回收站");
            break;
        default:
            label = t("Temporary files", "临时文件");
            break;
        }
        auto path = q(source.root.native());
        auto parent = table->invisibleRootItem();
        if (id != Trash) {
            int section = id == Cache ? Cache : System;
            auto& group = sections[section];
            if (!group) {
                group = new QTreeWidgetItem(table, {section == Cache ? t("Application data", "应用数据")
                                                                     : t("System storage", "系统存储")});
                group->setIcon(0, style()->standardIcon(section == Cache ? QStyle::SP_DirIcon
                                                                         : QStyle::SP_DriveHDIcon));
                auto font = group->font(0);
                font.setBold(true);
                group->setFont(0, font);
                group->setExpanded(section == Cache);
                addMeter(group);
            }
            parent = group;
        }
        auto item = new QTreeWidgetItem(
            parent, {label, QFileInfo(path).fileName(),
                     usage.missing ? "—" : bytes(usage.bytes) + (usage.partial ? " *" : ""), ""});
        if (id == Trash)
            item->setIcon(0, style()->standardIcon(QStyle::SP_TrashIcon));
        item->setData(0, Qt::UserRole, path);
        item->setToolTip(0, path);
        item->setToolTip(1, path);
        if (usage.partial)
            item->setToolTip(2, t("Partial scan", "部分路径无法读取"));
        item->setTextAlignment(2, Qt::AlignRight | Qt::AlignVCenter);
        item->setData(2, Qt::UserRole, qulonglong(usage.bytes));
        if (item->parent()) {
            auto total = parent->data(2, Qt::UserRole).toULongLong() + usage.bytes;
            bool partial =
                parent->data(2, Qt::UserRole + 1).toBool() || (usage.partial && !usage.missing);
            largest = std::max<std::uint64_t>(largest, total);
            parent->setData(2, Qt::UserRole, total);
            parent->setData(2, Qt::UserRole + 1, partial);
            parent->setText(2, bytes(total) + (partial ? " *" : ""));
            parent->setTextAlignment(2, Qt::AlignRight | Qt::AlignVCenter);
            parent->setText(1, t("%1 locations", "%1 个位置").arg(parent->childCount()));
        }
        largest = std::max(largest, usage.bytes);
        addMeter(item);
        for (QTreeWidgetItemIterator it(table); *it; ++it) {
            auto row = *it;
            if (!table->itemWidget(row, 3))
                continue;
            auto bar = table->itemWidget(row, 3)->findChild<QProgressBar*>();
            auto n = row->data(2, Qt::UserRole).toULongLong();
            bar->setValue(n ? std::max(8, qRound(1000.0 * n / largest)) : 0);
            bar->setToolTip(t("Relative to the largest category", "相对于占用最大的类别"));
        }
        auto button = new QPushButton(id == Browser ? t("Browse", "浏览") : t("Manage", "管理"));
        table->setItemWidget(item, 4, button);
        connect(button, &QPushButton::clicked, this, [=, this] { open(id, path); });
    }

  public:
    explicit Overview(Navigate nav) : open(std::move(nav)) {
        auto layout = new QVBoxLayout(this);
        layout->setContentsMargins(0, 0, 0, 0);
        layout->setSpacing(14);
        auto hero = new QFrame;
        hero->setObjectName("hero");
        hero->setFixedHeight(180);
        auto top = new QHBoxLayout(hero);
        top->setContentsMargins(20, 14, 32, 14);
        top->addWidget(gauge);
        top->addSpacing(15);
        auto info = new QVBoxLayout;
        info->addStretch();
        info->addWidget(new QLabel(t("Home volume · space used", "主目录所在磁盘 · 已用空间")));
        detail->setObjectName("heading");
        info->addWidget(detail);
        info->addStretch();
        top->addLayout(info, 1);
        top->addWidget(scan);
        layout->addWidget(hero);
        auto actions = new QHBoxLayout;
        actions->addWidget(note, 1);
        auto explore = new QPushButton(t("Browse selected folder", "浏览选中目录"));
        explore->setEnabled(false);
        connect(table, &QTreeWidget::currentItemChanged, this, [explore](QTreeWidgetItem* item) {
            explore->setEnabled(item && item->data(0, Qt::UserRole).isValid());
        });
        actions->addWidget(explore);
        layout->addLayout(actions);
        table->setRootIsDecorated(true);
        table->setHeaderLabels({t("Category", "类别"), t("Location", "位置"),
                                t("Disk usage", "占用空间"), t("Relative size", "相对大小"), ""});
        table->header()->setStretchLastSection(false);
        table->header()->setSectionResizeMode(1, QHeaderView::Stretch);
        table->setColumnWidth(0, 230);
        table->setColumnWidth(2, 125);
        table->setColumnWidth(3, 132);
        table->setColumnWidth(4, 102);
        layout->addWidget(table);
        connect(scan, &QPushButton::clicked, this, &Overview::refresh);
        connect(explore, &QPushButton::clicked, this, [this] {
            if (auto item = table->currentItem())
                open(Browser, item->data(0, Qt::UserRole).toString());
        });
        connect(table, &QTreeWidget::itemActivated, this, [this](auto item) {
            if (item->data(0, Qt::UserRole).isValid())
                open(Browser, item->data(0, Qt::UserRole).toString());
        });
        connect(qApp, &QCoreApplication::aboutToQuit, this, [this] { stop.request_stop(); });
        refresh();
    }
    ~Overview() {
        stop.request_stop();
        // The worker posts results to this widget until it observes cancellation.
        if (work.isRunning()) {
            try {
                work.waitForFinished();
            } catch (...) {
                // No UI remains to display the scan error.
            }
        }
    }
};
} // namespace
QWidget* overview(Navigate open) { return new Overview(std::move(open)); }

QWidget* preferences(bool about) {
    auto page = new QWidget;
    auto layout = new QFormLayout(page);
    layout->setVerticalSpacing(16);
    if (about) {
        for (auto& section : about_sections()) {
            auto title = new QLabel(q(section.title));
            title->setObjectName("heading");
            layout->addRow(title);
            for (auto& field : section.fields) {
                auto text = new QLabel(q(field.value));
                text->setTextFormat(Qt::PlainText);
                text->setTextInteractionFlags(Qt::TextSelectableByMouse);
                text->setWordWrap(true);
                layout->addRow(q(field.label), text);
            }
        }
        auto link = new QPushButton(t("View project on GitHub", "在 GitHub 查看项目"));
        layout->addRow(link);
        QObject::connect(link, &QPushButton::clicked, page,
                         [] { QDesktopServices::openUrl(QUrl("https://github.com/storm-1614/preen")); });
        return page;
    }
    auto settings = load_settings(settings_path());
    auto choice = [&](QString name, QStringList options, QString current) {
        auto combo = new QComboBox;
        combo->addItems(options);
        combo->setCurrentText(current);
        layout->addRow(name, combo);
        return combo;
    };
    auto theme = choice(t("Theme", "主题"), {"light", "dark", "auto", "mono"},
                        QFileInfo::exists(q(settings_path().native())) ? q(settings.theme) : "light");
    auto language = choice(t("Language", "语言"), {"default", "en", "zh-CN"},
                           settings.language == "zh" ? "zh-CN" : q(settings.language));
    auto frontend = choice(t("Terminal frontend", "终端前端"), {"default", "ftxui", "ncurses"},
                           q(settings.frontend));
    auto rules = new QLineEdit;
    QStringList ids;
    for (auto& id : settings.rules)
        ids << q(id);
    rules->setText(ids.join(", "));
    rules->setPlaceholderText(
        t("Comma-separated rule IDs, blank for all", "规则 ID 用逗号分隔，留空启用全部"));
    layout->addRow(t("Enabled rules", "启用规则"), rules);
    auto save = new QPushButton(t("Save settings", "保存设置"));
    save->setObjectName("primary");
    layout->addRow(save);
    auto status = new QLabel;
    layout->addRow(status);
    QObject::connect(save, &QPushButton::clicked, page, [=]() mutable {
        settings.theme = theme->currentText().toStdString();
        settings.language = language->currentIndex() ? language->currentText().toStdString() : "";
        settings.frontend = frontend->currentIndex() ? frontend->currentText().toStdString() : "";
        settings.rules.clear();
        for (auto id : rules->text().split(','))
            if (!id.trimmed().isEmpty())
                settings.rules.push_back(id.trimmed().toStdString());
        if (save_settings(settings, settings_path())) {
            applyTheme(q(settings.theme));
            status->setText(
                t("Saved. Restart to reload language and rules.", "已保存。重启后加载语言和规则。"));
        } else
            status->setText(t("Could not save settings", "无法保存设置"));
    });
    return page;
}
} // namespace preen::gui
