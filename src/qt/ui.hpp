#pragma once
#include <filesystem>
#include <QtWidgets>
#include <QtConcurrent/QtConcurrentRun>
#include "preen/byte_size.hpp"
#include "preen/i18n.hpp"
#include "preen/command.hpp"

namespace preen::gui {
inline QString q(std::string_view s) { return QString::fromUtf8(s.data(), s.size()); }
inline QString t(const char* en, const char* zh) { return q(ui_language()).startsWith("zh") ? zh : en; }
QString bytes(std::uint64_t);
bool confirm(QWidget*, QString title, QString details);
void focusCache(QWidget* page, const std::filesystem::path& root);
QWidget* packages(bool installed);
QWidget* systemPage(bool logs);
QWidget* files(bool trash);
QWidget* cache(bool apps);
using Navigate = std::function<void(int, QString)>;
enum Page {
    Home,
    Cache,
    Apps,
    Packages,
    Installed,
    System,
    Logs,
    Large,
    Trash,
    Browser,
    Settings,
    About
};
QWidget* overview(Navigate open);
QWidget* browser();
void browse(QWidget* page, QString path);
void applyTheme(QString theme);
QWidget* preferences(bool about);
} // namespace preen::gui
