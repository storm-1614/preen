#include "preview.hpp"
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

namespace preen::gui {
namespace {
class ElidedLabel final : public QLabel {
  public:
    ElidedLabel() {
        setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
        setTextFormat(Qt::PlainText);
    }
    void paintEvent(QPaintEvent*) override {
        QPainter painter(this);
        painter.setPen(palette().windowText().color());
        painter.drawText(contentsRect(), Qt::AlignVCenter | Qt::AlignLeft,
                         fontMetrics().elidedText(text(), Qt::ElideMiddle, contentsRect().width()));
    }
};
class Photo final : public QWidget {
  public:
    QImage image;
    void paintEvent(QPaintEvent*) override {
        if (image.isNull())
            return;
        QPainter p(this);
        p.setRenderHint(QPainter::SmoothPixmapTransform);
        auto area = rect().adjusted(10, 10, -10, -10);
        auto size = image.size().scaled(area.size(), Qt::KeepAspectRatio);
        if (size.width() > image.width())
            size = image.size();
        QRect bounds(QPoint(), size);
        bounds.moveCenter(area.center());
        p.drawImage(bounds, image);
    }
};
struct Result {
    QImage image;
    QString text;
    QString note;
    QString type;
    bool partial = false;
};

// Work on a single nonblocking descriptor. A changed selection must not
// accidentally preview a FIFO or a symlink put in place of a regular file.
Result inspect(const QString& path) {
    Result out;
    out.note = q(preen::tr("preview.unavailable"));
    int fd = ::open(QFile::encodeName(path).constData(), O_RDONLY | O_CLOEXEC | O_NONBLOCK | O_NOFOLLOW);
    if (fd < 0)
        return out;
    QFile file;
    if (!file.open(fd, QIODevice::ReadOnly, QFileDevice::AutoCloseHandle)) {
        ::close(fd);
        return out;
    }
    struct stat st{};
    if (fstat(fd, &st) || !S_ISREG(st.st_mode))
        return out;
    constexpr int limit = 64 * 1024;
    auto data = file.peek(limit + 1);
    auto mime = QMimeDatabase().mimeTypeForFileNameAndData(path, data);
    out.type = mime.name();
    if (data.isEmpty()) {
        if (!st.st_size)
            out.note = q(preen::tr("preview.empty"));
        return out;
    }
    if (out.type.startsWith("image/") && out.type != "image/svg+xml") {
        out.note = q(preen::tr("preview.image_failed"));
        QImageReader reader(&file);
        reader.setAutoTransform(true);
        auto size = reader.size();
        if (!size.isValid() || qint64(size.width()) * size.height() > 48000000)
            return out;
        if (size.width() > 1600 || size.height() > 1600)
            reader.setScaledSize(size.scaled(1600, 1600, Qt::KeepAspectRatio));
        out.image = reader.read();
        if (!out.image.isNull())
            out.note = QString("%1 × %2 px").arg(size.width()).arg(size.height());
        return out;
    }
    out.note = q(preen::tr("preview.binary"));
    if (data.contains('\0'))
        return out;
    if (data.size() > limit) {
        out.partial = true;
        int end = limit;
        while (end > 0 && (data[end] & 0xc0) == 0x80)
            --end;
        data.truncate(end);
    }
    if (!data.isValidUtf8())
        return out;
    out.text = QString::fromUtf8(data);
    out.text.remove(QRegularExpression("[\\x00-\\x08\\x0b\\x0c\\x0e-\\x1f\\x7f]"));
    out.note.clear();
    return out;
}

QString permissions(QFileInfo file) {
    QString result;
    for (int bit : {0x4000, 0x2000, 0x1000, 0x40, 0x20, 0x10, 4, 2, 1})
        result += file.permissions().testFlag(QFile::Permission(bit)) ? QString("rwx")[result.size() % 3]
                                                                      : QChar('-');
    return result;
}
} // namespace

// Some desktops activate items on a single click. Keep selection preview-only.
void onFileActivation(QTreeWidget* tree, std::function<void(QTreeWidgetItem*)> action) {
    QObject::connect(tree, &QTreeWidget::itemDoubleClicked, tree, action);
    for (auto key : {Qt::Key_Return, Qt::Key_Enter}) {
        auto shortcut = new QShortcut(QKeySequence(key), tree);
        shortcut->setContext(Qt::WidgetShortcut);
        QObject::connect(shortcut, &QShortcut::activated, tree, [tree, action] {
            if (auto row = tree->currentItem(); row && !row->isDisabled() && !row->isHidden())
                action(row);
        });
    }
}

void openFile(QWidget* owner, const QString& path) {
    QFileInfo file(path);
    if (file.isSymLink() || !file.isFile()) {
        QMessageBox::warning(owner, "Preen", t("This file is no longer available.", "文件已不可用。"));
        return;
    }
    if (file.isExecutable() || QMimeDatabase().mimeTypeForFile(file).name() == "application/x-desktop" ||
        file.suffix().compare("desktop", Qt::CaseInsensitive) == 0) {
        if (QMessageBox::question(owner, "Preen",
                                  t("This file may run a program. Open it with the default application?",
                                    "该文件可能启动程序，仍要使用默认应用打开吗？"),
                                  QMessageBox::Yes | QMessageBox::Cancel,
                                  QMessageBox::Cancel) != QMessageBox::Yes)
            return;
    }
    if (!QDesktopServices::openUrl(QUrl::fromLocalFile(file.absoluteFilePath())))
        QMessageBox::warning(owner, "Preen",
                             t("Cannot open file. Check your default applications.",
                               "无法打开文件，请检查系统的默认应用设置。"));
}

FilePane::FilePane() : title(new ElidedLabel), subtitle(new ElidedLabel), photo(new Photo) {
    setObjectName("filePane");
    setMinimumWidth(278);
    photo->setObjectName("photoPreview");
    auto layout = new QVBoxLayout(this);
    layout->setContentsMargins(14, 14, 14, 12);
    layout->setSpacing(10);
    auto heading = new QHBoxLayout;
    heading->addWidget(icon);
    auto names = new QVBoxLayout;
    names->setSpacing(3);
    title->setObjectName("fileTitle");
    subtitle->setObjectName("muted");
    names->addWidget(title);
    names->addWidget(subtitle);
    heading->addLayout(names, 1);
    open->setText(t("Open", "打开"));
    open->setObjectName("openFile");
    open->setToolTip(t("Open in default application", "使用默认应用打开"));
    heading->addWidget(open);
    layout->addLayout(heading);
    auto bar = new QHBoxLayout;
    tabs->setDrawBase(false);
    tabs->addTab(t("Preview", "预览"));
    tabs->addTab(t("Properties", "属性"));
    bar->addWidget(tabs);
    bar->addStretch();
    wrap->setText(t("Wrap", "换行"));
    wrap->setChecked(true);
    bar->addWidget(wrap);
    layout->addLayout(bar);
    message->setTextFormat(Qt::PlainText);
    message->setAlignment(Qt::AlignCenter);
    message->setWordWrap(true);
    message->setObjectName("muted");
    properties->setWidgetResizable(true);
    properties->setFrameShape(QFrame::NoFrame);
    pages->addWidget(message);
    pages->addWidget(editor);
    pages->addWidget(photo);
    pages->addWidget(properties);
    layout->addWidget(pages, 1);
    auto footer = new QHBoxLayout;
    status->setObjectName("muted");
    status->setWordWrap(true);
    footer->addWidget(status, 1);
    copy->setText(t("Copy path", "复制路径"));
    footer->addWidget(copy);
    layout->addLayout(footer);
    editor->setLineWrapMode(QPlainTextEdit::WidgetWidth);
    connect(wrap, &QCheckBox::toggled, this, [this](bool value) {
        editor->setLineWrapMode(value ? QPlainTextEdit::WidgetWidth : QPlainTextEdit::NoWrap);
    });
    connect(tabs, &QTabBar::currentChanged, this, [this] { showContent(); });
    connect(open, &QPushButton::clicked, this, [this] { openFile(this, path); });
    connect(copy, &QPushButton::clicked, this, [this] { QApplication::clipboard()->setText(path); });
    delay.setSingleShot(true);
    delay.setInterval(90);
    connect(&delay, &QTimer::timeout, this, &FilePane::read);
    select({});
}

void FilePane::showContent() {
    pages->setCurrentWidget(tabs->currentIndex() ? static_cast<QWidget*>(properties) : content);
    wrap->setVisible(pages->currentWidget() == editor);
}

void FilePane::select(QString filename, QString allocated) {
    ++generation;
    delay.stop();
    path = filename;
    content = message;
    status->clear();
    editor->clear();
    static_cast<Photo*>(photo)->image = {};
    bool empty = filename.isEmpty();
    tabs->setVisible(!empty);
    copy->setVisible(!empty);
    open->hide();
    icon->clear();
    subtitle->clear();
    title->setText(t("File preview", "文件预览"));
    title->setToolTip(filename);
    subtitle->setToolTip({});
    message->setText(t("Select a file to preview it here.", "选择文件后在此处预览"));
    auto box = new QWidget;
    properties->setWidget(box);
    if (empty) {
        tabs->setCurrentIndex(0);
        showContent();
        return;
    }
    QFileInfo file(filename);
    auto mime = QMimeDatabase().mimeTypeForFile(filename, QMimeDatabase::MatchExtension);
    bool link = file.isSymLink(), dir = !link && file.isDir(), regular = !link && file.isFile();
    auto type = link ? t("Symbolic link", "符号链接") : dir ? t("Folder", "文件夹") : mime.comment();
    auto glyph = dir ? style()->standardIcon(QStyle::SP_DirIcon)
                     : QIcon::fromTheme(mime.iconName(), style()->standardIcon(QStyle::SP_FileIcon));
    icon->setPixmap(glyph.pixmap(34));
    title->setText(file.fileName());
    auto size = regular ? bytes(file.size()) : allocated;
    subtitle->setText(type + (size.isEmpty() ? QString{} : "  ·  " + size));
    subtitle->setToolTip(subtitle->text());
    auto fields = new QVBoxLayout(box);
    fields->setContentsMargins(5, 8, 5, 8);
    fields->setSpacing(4);
    auto field = [&](QString key, QString value) {
        if (value.isEmpty())
            return;
        auto caption = new QLabel(key);
        caption->setObjectName("muted");
        fields->addWidget(caption);
        auto label = new QLabel(value);
        label->setTextFormat(Qt::PlainText);
        label->setWordWrap(true);
        label->setTextInteractionFlags(Qt::TextSelectableByMouse);
        label->setMinimumWidth(0);
        label->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
        fields->addWidget(label);
        fields->addSpacing(8);
    };
    field(t("Location", "位置"), path);

    if (link)
        field(t("Target", "链接目标"), file.symLinkTarget());
    if (regular)
        field(t("Size", "文件大小"), size);
    field(t("On disk", "占用空间"), allocated);
    field(t("Modified", "修改时间"), file.lastModified().toString("yyyy-MM-dd HH:mm:ss"));
    field(t("Owner · permissions", "所有者 · 权限"), file.owner() + "  ·  " + permissions(file));
    fields->addStretch();
    if (regular) {
        open->show();
        message->setText(t("Loading preview…", "正在加载预览…"));
        delay.start();
    } else {
        message->setText(dir    ? t("Expand this folder in the tree.", "在左侧展开目录查看内容。")
                         : link ? t("Symbolic links are not followed.", "不跟随符号链接。")
                                : q(preen::tr("preview.unavailable")));
    }
    showContent();
}

void FilePane::read() {
    auto watcher = new QFutureWatcher<Result>(this);
    connect(watcher, &QFutureWatcher<Result>::finished, this, [this, watcher, id = generation] {
        watcher->deleteLater();
        if (id != generation)
            return;
        auto result = watcher->result();
        subtitle->setToolTip(result.type);
        if (!result.image.isNull()) {
            static_cast<Photo*>(photo)->image = result.image;
            content = photo;
            status->setText(result.note);
        } else if (!result.text.isEmpty()) {
            setCode(editor, result.text, path);
            content = editor;
            status->setText(result.partial
                                ? t("UTF-8 · first 64 KiB", "UTF-8 · 仅前 64 KiB")
                                : t("UTF-8 · %1 lines", "UTF-8 · %1 行").arg(editor->blockCount()));
        } else {
            message->setText(result.note);
            status->setText(result.type);
        }
        showContent();
    });
    watcher->setFuture(QtConcurrent::run(inspect, path));
}
} // namespace preen::gui
