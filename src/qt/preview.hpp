#pragma once
#include "ui.hpp"

namespace preen::gui {
QPlainTextEdit* codeView();
void setCode(QPlainTextEdit*, const QString& text, const QString& filename);
void onFileActivation(QTreeWidget* tree, std::function<void(QTreeWidgetItem*)> action);
void openFile(QWidget* owner, const QString& path);

class FilePane final : public QFrame {
    QString path;
    QLabel* title;
    QLabel* subtitle;
    QLabel* icon = new QLabel;
    QLabel* status = new QLabel;
    QLabel* message = new QLabel;
    QPushButton* open = new QPushButton;
    QPushButton* copy = new QPushButton;
    QCheckBox* wrap = new QCheckBox;
    QStackedWidget* pages = new QStackedWidget;
    QPlainTextEdit* editor = codeView();
    QWidget* photo;
    QScrollArea* properties = new QScrollArea;
    QTabBar* tabs = new QTabBar;
    QWidget* content = message;
    QTimer delay;
    quint64 generation = 0;
    void read();
    void showContent();

  public:
    FilePane();
    void select(QString filename, QString allocated = {});
};
} // namespace preen::gui
