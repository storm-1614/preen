#include "ui.hpp"
#include "preen/cleanup_rules.hpp"
#include "preen/process.hpp"
#include "preen/settings.hpp"
#include "preen/version.hpp"
#include <iostream>

namespace preen::gui {
// Keep sudo and package-manager prompts in a real terminal. The wrapper
// reports the child's exit status even when the emulator returns its own.
static CommandOutput terminal(std::span<const std::string> args, std::span<const std::string> env) {
    QTemporaryDir dir;
    if (!dir.isValid())
        return {-1, dir.errorString().toStdString()};
    QStringList launch;
    for (auto cmd : {"/usr/bin/konsole --nofork -e", "/usr/bin/gnome-terminal --wait --",
                     "/usr/bin/kitty -e", "/usr/bin/xterm -e", "/usr/bin/alacritty -e",
                     "/usr/bin/xfce4-terminal --disable-server -x", "/usr/bin/x-terminal-emulator -e"}) {
        launch = QString(cmd).split(' ');
        if (QFileInfo(launch.first()).isExecutable())
            break;
        launch.clear();
    }
    if (launch.empty()) {
        return {-1, t("No supported terminal installed", "未安装受支持的终端").toStdString()};
    }
    auto exe = launch.takeFirst();
    QFile status(dir.filePath("status"));
    launch << "/bin/sh" << "-c" << R"(result=$1
shift
"$@"
code=$?
printf '%d\n' "$code" > "$result"
if [ "$code" -ne 0 ]; then printf 'Exit %d. Press Enter to close.' "$code"; read -r answer; fi
exit "$code")"
           << "preen" << status.fileName();
    if (!env.empty()) {
        launch << "/usr/bin/env" << "-i";
        for (auto& entry : env)
            launch << q(entry);
    }
    for (auto& arg : args) {
        if (q(arg).toStdString() != arg)
            return {-1, "Invalid UTF-8 argument"};
        launch << q(arg);
    }
    QProcess process;
    process.start(exe, launch);
    if (!process.waitForFinished(-1) || !status.open(QIODevice::ReadOnly))
        return {-1, t("Terminal closed without a result", "终端未返回执行结果").toStdString()};
    bool ok = false;
    int code = status.readAll().trimmed().toInt(&ok);
    return {ok ? code : -1, {}};
}
} // namespace preen::gui

int main(int argc, char** argv) {
    using namespace preen;
    using namespace preen::gui;
    if (argc == 2 && (std::string_view(argv[1]) == "--version" || std::string_view(argv[1]) == "-v")) {
        std::cout << version_line() << '\n';
        return 0;
    }
    QApplication app(argc, argv);
    app.setApplicationName("Preen");
    app.setApplicationVersion(q(version));
    app.setStyle("Fusion");
    QCommandLineParser parser;
    parser.addHelpOption();
    parser.addPositionalArgument("directory", "Browse a directory", "[directory]");
    parser.addOption({"theme", "auto, light, dark, mono", "name"});
    parser.process(app);
    if (parser.positionalArguments().size() > 1)
        parser.showHelp(2);
    try {
        auto settings = load_settings(settings_path());
        auto lang = qEnvironmentVariable("PREEN_LANG", q(settings.language));
        if (!lang.isEmpty())
            set_ui_language(lang.toStdString());
        set_enabled_rule_ids(settings.rules);
        (void)default_cleanup_rules();
        terminal_launcher = terminal;
        applyTheme(
            parser.value("theme").isEmpty()
                ? qEnvironmentVariable("PREEN_THEME", QFileInfo::exists(q(settings_path().native()))
                                                          ? q(settings.theme)
                                                          : "light")
                : parser.value("theme"));
        QWidget window;
        window.setWindowTitle("Preen  ·  " + q(version));
        window.setWindowIcon(QIcon(":/preen.svg"));
        window.resize(1160, 780);
        auto help = new QShortcut(QKeySequence::HelpContents, &window);
        QObject::connect(help, &QShortcut::activated, &window, [&] {
            QMessageBox::information(
                &window, t("Keyboard shortcuts", "快捷键"),
                t("Double-click   Open a file or expand a folder\nSpace   Toggle a checkbox\nCtrl+F   "
                  "Find in "
                  "the current page\nF3 / Shift+F3   Next / previous result\nCtrl+,   Settings\nEsc   "
                  "Cancel a dialog\n\nReview the plan before confirming. Privileged actions open a "
                  "terminal.",
                  "双击   使用默认应用打开文件或展开目录\n空格   切换勾选\nCtrl+F   搜索当前页面\nF3 / "
                  "Shift+F3   "
                  "下一个 / 上一个结果\nCtrl+,   设置\nEsc   "
                  "取消对话框\n\n执行前请核对清理计划。需要管理员权限的操作会打开终端。"));
        });
        auto shell = new QHBoxLayout(&window);
        shell->setContentsMargins(0, 0, 0, 0);
        shell->setSpacing(0);
        auto rail = new QFrame;
        rail->setObjectName("rail");
        rail->setFixedWidth(210);
        auto sidebar = new QVBoxLayout(rail);
        sidebar->setContentsMargins(14, 22, 14, 16);
        auto brand = new QLabel("  Preen");
        brand->setObjectName("brand");
        auto logo = new QLabel;
        logo->setPixmap(window.windowIcon().pixmap(36));
        auto row = new QHBoxLayout;
        row->addSpacing(10);
        row->addWidget(logo);
        row->addWidget(brand, 1);
        sidebar->addLayout(row);
        sidebar->addSpacing(18);
        shell->addWidget(rail);
        auto body = new QVBoxLayout;
        body->setContentsMargins(25, 22, 25, 20);
        body->setSpacing(16);
        auto title = new QLabel;
        title->setObjectName("heading");
        auto heading = new QHBoxLayout;
        heading->addWidget(title, 1);
        auto guide = new QPushButton(t("Help   F1", "帮助   F1"));
        QObject::connect(guide, &QPushButton::clicked, help, &QShortcut::activated);
        heading->addWidget(guide);
        body->addLayout(heading);
        auto pages = new QStackedWidget;
        body->addWidget(pages, 1);
        shell->addLayout(body, 1);
        QStringList names = {t("Overview", "存储概览"),
                             t("App caches", "应用缓存"),
                             t("App data", "特定软件"),
                             t("Package cache", "软件包缓存"),
                             t("Installed apps", "已安装软件"),
                             t("System cache", "系统缓存"),
                             t("Logs", "日志清理"),
                             t("Large files", "大文件"),
                             t("Trash", "回收站"),
                             t("Disk explorer", "磁盘浏览"),
                             t("Settings", "设置"),
                             t("About", "关于")};
        QStringList icons = {
            "view-dashboard",      "edit-clear",     "applications-other", "package-x-generic",
            "applications-system", "drive-harddisk", "text-x-log",         "document-open",
            "user-trash",          "folder",         "preferences-system", "help-about"};
        // Draw the same line icons on desktops with different icon themes.
        const QStringList paths = {
            "M3 3H10V10H3Z M14 3H21V10H14Z M3 14H10V21H3Z M14 14H21V21H14Z",
            "M14 10L20 4 M11 8L16 13L10 20H3V15Z M7 16L10 19 M4 4V8 M2 6H6",
            "M3 4H21V20H3Z M3 9H21 M8 9V20 M12 13H17 M12 16H15",
            "M12 2L22 7V17L12 22L2 17V7Z M2 7L12 12L22 7 M12 12V22 M7 4.5L17 9.5",
            "M3 4H21V17H3Z M8 21H16 M12 17V21 M8 10L11 13L16 8",
            "M3 13L6 4H18L21 13V20H3Z M3 13H21 M7 16.5H8 M11 16.5H12",
            "M5 3H16L20 7V21H5Z M15 3V8H20 M9 12H16 M9 16H14",
            "M4 3H15L19 7V12 M4 3V21H13 M14 3V8H19 M19 15A4 4 0 1 0 19 20L22 23 M19 20A4 4 0 0 0 19 15",
            "M3 6H21 M9 6V3H15V6 M5 6L6 21H18L19 6 M10 10V17 M14 10V17",
            "M2 5H9L12 8H22V20H2Z M2 11H22",
            "M3 6H8 M12 6H21 M3 12H14 M18 12H21 M3 18H6 M10 18H21 M8 4H12V8H8Z M14 10H18V14H14Z M6 "
            "16H10V20H6Z",
            "M12 2A10 10 0 1 1 11.99 2Z M12 11V17 M12 7V7.4"};
        auto group = new QButtonGroup(&window);
        Navigate open = [&](int id, QString path) {
            auto page = pages->widget(id);
            if (!page->layout()) {
                auto layout = new QVBoxLayout(page);
                layout->setContentsMargins(0, 0, 0, 0);
                QWidget* content = nullptr;
                switch (id) {
                case Home:
                    content = overview(open);
                    break;
                case Cache:
                case Apps:
                    content = cache(id == Apps);
                    break;
                case Packages:
                case Installed:
                    content = packages(id == Installed);
                    break;
                case System:
                case Logs:
                    content = systemPage(id == Logs);
                    break;
                case Large:
                case Trash:
                    content = files(id == Trash);
                    break;
                case Browser:
                    content = browser();
                    if (path.isEmpty())
                        path = QDir::homePath();
                    break;
                default:
                    content = preferences(id == About);
                    break;
                }
                layout->addWidget(content);
            }
            auto content = page->layout()->itemAt(0)->widget();
            if (id == Browser && !path.isEmpty())
                browse(content, path);
            if (id == Cache && !path.isEmpty())
                focusCache(content, path.toStdString());
            group->button(id)->setChecked(true);
            title->setText(names[id]);
            pages->setCurrentIndex(id);
        };
        for (int i = 0; i < names.size(); ++i) {
            if (i == Settings)
                sidebar->addStretch();
            if (i == Packages || i == Large)
                sidebar->addSpacing(9);
            auto button = new QPushButton("  " + names[i]);
            button->setObjectName("nav");
            auto icon =
                QString(
                    R"(<svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 24 24" width="48" height="48"><path d="%1" fill="none" stroke="#5489cb" stroke-width="1.8" stroke-linejoin="round" stroke-linecap="round"/></svg>)")
                    .arg(paths[i]);
            QPixmap pixmap;
            if (pixmap.loadFromData(icon.toUtf8(), "SVG"))
                button->setIcon(QIcon(pixmap));
            else
                button->setIcon(
                    QIcon::fromTheme(icons[i], window.style()->standardIcon(QStyle::SP_DirIcon)));
            button->setIconSize({20, 20});
            button->setCheckable(true);
            group->addButton(button, i);
            sidebar->addWidget(button);
            pages->addWidget(new QWidget);
        }
        sidebar->addWidget(new QLabel("    " + q(version)));
        QObject::connect(group, &QButtonGroup::idClicked, &window, [&](int i) { open(i, {}); });
        auto shortcut = [&](QKeySequence key, auto action) {
            QObject::connect(new QShortcut(key, &window), &QShortcut::activated, &window, action);
        };
        shortcut(QKeySequence("Ctrl+,"), [&] { open(Settings, {}); });
        shortcut(QKeySequence::Find, [&] {
            for (auto field : pages->currentWidget()->findChildren<QLineEdit*>()) {
                if (field->isVisible() && !field->placeholderText().isEmpty()) {
                    field->setFocus();
                    field->selectAll();
                    break;
                }
            }
        });
        for (int step : {-1, 1})
            shortcut(QKeySequence(step > 0 ? "F3" : "Shift+F3"), [&, step] {
                auto list = pages->currentWidget()->findChild<QTreeWidget*>();
                if (!list || !list->isEnabled())
                    return;
                auto item = list->currentItem();
                auto next = item ? (step > 0 ? list->itemBelow(item) : list->itemAbove(item)) : nullptr;
                if (!next) {
                    for (int i = 0; i < list->topLevelItemCount(); ++i) {
                        auto row = list->topLevelItem(step > 0 ? i : list->topLevelItemCount() - 1 - i);
                        if (row->isHidden())
                            continue;
                        next = row;
                        if (step < 0)
                            while (auto child = list->itemBelow(next))
                                next = child;
                        break;
                    }
                }
                if (next)
                    list->setCurrentItem(next);
            });
        auto path = parser.positionalArguments().value(0);
        open(path.isEmpty() ? Home : Browser, path);
        window.show();
        int code = app.exec();
        QThreadPool::globalInstance()->waitForDone();
        return code;
    } catch (const std::exception& e) {
        QMessageBox::critical(nullptr, "Preen", q(e.what()));
        return 1;
    }
}
