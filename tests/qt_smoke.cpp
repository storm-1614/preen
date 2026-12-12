#include "../src/qt/preview.hpp"
#include "preen/large_files.hpp"

#include <iostream>
#include <memory>
#include <stdexcept>

class FileHandler final : public QObject {
    Q_OBJECT
  public:
    QUrl received;
  public slots:
    void record(const QUrl& url) { received = url; }
};

namespace {
void check(bool ok, const QString& reason) {
    if (!ok)
        throw std::runtime_error(reason.toStdString());
}

void fixture(const QString& path, const QByteArray& contents) {
    check(QDir().mkpath(QFileInfo(path).absolutePath()), "Cannot create fixture directory");
    QFile file(path);
    check(file.open(QIODevice::WriteOnly | QIODevice::NewOnly) &&
              file.write(contents) == contents.size(),
          "Cannot write " + path);
}

void exercise(QWidget* widget, const QString& expected, const QString& original) {
    std::unique_ptr<QWidget> page(widget);
    page->resize(940, 620);
    page->show();
    auto tree = page->findChild<QTreeWidget*>();
    auto search = page->findChild<QLineEdit*>();
    auto action = page->findChild<QPushButton*>("primary");
    check(tree && search && action, "Missing controls for " + expected);
    QElapsedTimer timer;
    timer.start();
    while ((!tree->isEnabled() || !tree->topLevelItemCount()) && timer.elapsed() < 5000) {
        QApplication::processEvents();
        QThread::msleep(5);
    }
    check(tree->topLevelItemCount() == 1, "Expected one item for " + expected);
    search->setText("no-such-fixture");
    check(!tree->topLevelItemCount() || tree->topLevelItem(0)->isHidden(),
          "Filter failed for " + expected);
    search->clear();
    auto item = tree->topLevelItem(0);
    check(item && !item->isHidden() && item->checkState(0) == Qt::Unchecked,
          "Unexpected initial selection");
    check(item->childCount() > 0 && !item->text(0).contains('/'), "Expected a branch for " + expected);
    if (expected == "sample.png") {
        auto images = item->child(0);
        check(images->text(0) == "images" && images->childCount() == 2, "Cache hierarchy missing");
        images->child(0)->setCheckState(0, Qt::Checked);
        check(images->checkState(0) == Qt::PartiallyChecked &&
                  item->checkState(0) == Qt::PartiallyChecked,
              "Missing partial selection");
        item->setCheckState(0, Qt::Unchecked);
        search->setText(expected);
        check(item->isExpanded() && images->isExpanded(), "Search did not reveal nested hit");
    }
    item->setCheckState(0, Qt::Checked);
    if (expected == "sample.png") {
        search->clear();
        check(item->checkState(0) == Qt::PartiallyChecked, "Filtered selection included hidden file");
    } else {
        check(item->child(0)->checkState(0) == Qt::Checked, "Group did not mark its child");
    }
    check(action->isEnabled(), "Disabled action for " + expected);
    bool reviewed = false;
    QTimer::singleShot(0, page.get(), [&] {
        auto dialog = qobject_cast<QDialog*>(QApplication::activeModalWidget());
        if (!dialog)
            return;
        auto review = dialog->findChild<QPlainTextEdit*>();
        auto buttons = dialog->findChild<QDialogButtonBox*>();
        if (review && review->isReadOnly() && review->toPlainText().contains(expected) &&
            !review->toPlainText().contains("other.png") && buttons) {
            for (auto button : buttons->buttons()) {
                if (buttons->buttonRole(button) == QDialogButtonBox::RejectRole) {
                    reviewed = true;
                    button->click();
                    return;
                }
            }
        }
        dialog->reject();
    });
    action->click();
    check(reviewed, "Missing review or cancel button for " + expected);
    QThreadPool::globalInstance()->waitForDone();
    QFile file(original);
    check(file.open(QIODevice::ReadOnly) && file.readAll() == "fixture", "Cancel changed " + original);
}
} // namespace

int main(int argc, char** argv) try {
    QTemporaryDir temp;
    check(temp.isValid(), "Cannot create temporary home");
    const auto home = temp.path();
    qputenv("QT_QPA_PLATFORM", "offscreen");
    qputenv("HOME", home.toUtf8());
    qputenv("XDG_DATA_HOME", (home + "/.local/share").toUtf8());
    qputenv("XDG_CACHE_HOME", (home + "/.cache").toUtf8());
    qputenv("XDG_CONFIG_HOME", (home + "/.config").toUtf8());
    qputenv("PREEN_MOUNTS_FILE", (home + "/mounts").toUtf8());
    qputenv("PREEN_RULES_DIR", (home + "/rules").toUtf8());
    fixture(home + "/mounts", "");
    fixture(home + "/rules/pacman.toml", "version=1\ntype='pacman'\nkeep=2\n");
    fixture(home + "/rules/cache.toml",
            "version=1\ntype='files'\nid='demo'\nlabel='Fixture'\nroot='demo'\n"
            "directories=['images']\nfile_pattern='(sample|other)[.]png'\n");
    fixture(home + "/rules/apps/demo.toml", "version=1\nid='demo'\nname='Demo'\n"
                                            "[[targets]]\nkind='cache'\npaths=['~/.demo/cache']\n");
    const auto image = home + "/.cache/demo/images/sample.png";
    fixture(home + "/.cache/demo/images/other.png", "fixture");
    const auto data = home + "/.demo/cache/example.txt";
    const auto trash = home + "/.local/share/Trash";
    const auto disk = home + "/Downloads/sample.iso";
    for (auto path : {image, data, trash + "/files/old.txt", disk})
        fixture(path, "fixture");
    fixture(trash + "/info/old.txt.trashinfo",
            "[Trash Info]\nPath=" + home.toUtf8() +
                "/Documents/old.txt\nDeletionDate=2024-01-01T00:00:00\n");
    QApplication app(argc, argv);
    preen::set_ui_language("en");
    preen::gui::applyTheme("light");
    {
        std::unique_ptr<QWidget> page(preen::gui::browser());
        page->show();
        preen::gui::browse(page.get(), home + "/.demo");
        auto tree = page->findChild<QTreeWidget*>();
        QElapsedTimer timer;
        timer.start();
        while (!tree->topLevelItemCount() && timer.elapsed() < 5000) {
            QApplication::processEvents();
            QThread::msleep(5);
        }
        check(tree->topLevelItemCount() == 1, "Directory scan failed");
        auto folder = tree->topLevelItem(0);
        check(folder->text(0) == "cache" && !folder->childCount(), "Expected a lazy folder");
        folder->setExpanded(true);
        timer.restart();
        while (!folder->childCount() && timer.elapsed() < 5000) {
            QApplication::processEvents();
            QThread::msleep(5);
        }
        check(folder->childCount() == 1 && folder->child(0)->text(0) == "example.txt",
              "Expanding a directory should retain its parent");
        tree->setCurrentItem(folder->child(0));
        auto details = page->findChild<QPlainTextEdit*>();
        timer.restart();
        while (details->toPlainText().isEmpty() && timer.elapsed() < 5000) {
            QApplication::processEvents();
            QThread::msleep(5);
        }
        check(details->isReadOnly() && details->toPlainText().contains("fixture"),
              "Read-only text preview failed");
        FileHandler handler;
        QDesktopServices::setUrlHandler("file", &handler, "record");
        tree->itemActivated(folder->child(0), 0);
        check(handler.received.isEmpty(), "Single-click activation should only preview");
        tree->itemDoubleClicked(folder->child(0), 0);
        QDesktopServices::unsetUrlHandler("file");
        check(handler.received.toLocalFile() == data, "Activation did not dispatch the local file");
    }
    preen::gui::applyTheme("dark");
    {
        preen::gui::FilePane pane;
        pane.resize(400, 580);
        pane.show();
        auto code = home + "/file #1.js";
        fixture(code, QByteArray("const message = 'test';\n").repeated(4000));
        pane.select(data);
        pane.select(code);
        auto view = pane.findChild<QPlainTextEdit*>();
        QElapsedTimer timer;
        timer.start();
        while (view->toPlainText().isEmpty() && timer.elapsed() < 5000) {
            QApplication::processEvents();
            QThread::msleep(5);
        }
        check(view->isVisible() && view->blockCount() > 24 && view->toPlainText().startsWith("const") &&
                  view->toPlainText().size() <= 65536,
              "Bounded code preview failed");
        check(!view->document()->firstBlock().layout()->formats().isEmpty(), "Highlighting missing");
        pane.findChild<QTabBar*>()->setCurrentIndex(1);
        check(!view->isVisible(), "Properties must be separate from content");
        auto png = home + "/preview.png";
        QImage image(30, 20, QImage::Format_RGB32);
        image.fill(Qt::blue);
        check(image.save(png), "Image fixture failed");
        pane.findChild<QTabBar*>()->setCurrentIndex(0);
        pane.select(png);
        auto photo = pane.findChild<QWidget*>("photoPreview");
        timer.restart();
        while (photo && !photo->isVisible() && timer.elapsed() < 5000) {
            QApplication::processEvents();
            QThread::msleep(5);
        }
        check(photo && photo->isVisible(), "Image preview failed");
        pane.select({});
        check(view->toPlainText().isEmpty(), "Stale preview after deselection");
    }
    // Seed the index to test the default threshold without allocating a large file.
    preen::LargeFileResult result;
    preen::LargeFile file;
    file.path = disk.toStdString();
    file.relative_path = "Downloads/sample.iso";
    file.allocated_bytes = 128ULL * 1024 * 1024;
    result.files.push_back(file);
    std::error_code error;
    check(preen::LargeFileIndex{}.save(home.toStdString(), result, error),
          "Cannot create fixture index");
    exercise(preen::gui::files(false), "sample.iso", disk);
    exercise(preen::gui::files(true), "old.txt", trash + "/files/old.txt");
    exercise(preen::gui::cache(false), "sample.png", image);
    exercise(preen::gui::cache(true), "Demo", data);
    return 0;
} catch (const std::exception& error) {
    std::cerr << error.what() << '\n';
    return 1;
}

#include "qt_smoke.moc"
