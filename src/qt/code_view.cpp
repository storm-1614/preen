#include "preview.hpp"

namespace preen::gui {
namespace {

enum class Syntax { plain, cpp, script, python, json, config, shell };

Syntax syntaxFor(const QString& filename) {
    const QFileInfo file(filename);
    const auto ext = file.suffix().toLower();
    static const QHash<QString, Syntax> languages = [] {
        QHash<QString, Syntax> map;
        auto add = [&](Syntax syntax, const QString& extensions) {
            for (const auto& extension : extensions.split(' '))
                map.insert(extension, syntax);
        };
        add(Syntax::cpp, "c h cc hh cpp hpp cxx hxx inl cu cs java go rs");
        add(Syntax::script, "js jsx mjs cjs ts tsx mts cts");
        add(Syntax::python, "py pyw pyi");
        add(Syntax::json, "json jsonc jsonl geojson");
        add(Syntax::config, "toml yaml yml ini conf cfg desktop env");
        add(Syntax::shell, "sh zsh bash fish bashrc zshrc profile");
        return map;
    }();
    return file.fileName() == "PKGBUILD" ? Syntax::shell : languages.value(ext, Syntax::plain);
}

class Highlighter final : public QSyntaxHighlighter {
    enum State { normal, comment, tripleSingle, tripleDouble, templateString };
    Syntax syntax = Syntax::plain;
    QSet<QString> keywords;
    QColor keyword, literal, string, muted, name;

    void highlightBlock(const QString& text) override {
        if (syntax == Syntax::plain)
            return;
        const bool slash = syntax == Syntax::cpp || syntax == Syntax::script || syntax == Syntax::json;
        const QStringView line(text);
        const int end = text.size();
        auto at = [&](int pos) { return pos < end ? line[pos] : QChar(); };
        auto nextToken = [&](int pos) {
            while (pos < end && line[pos].isSpace())
                ++pos;
            return at(pos);
        };
        int state = std::max(0, previousBlockState());
        int i = 0;
        while (i < end) {
            const int start = i;
            const auto ch = line[i];
            const auto rest = line.sliced(i);
            if (state == comment || (state == normal && slash && rest.startsWith(u"/*"))) {
                const auto close = line.indexOf(u"*/", i + (state == comment ? 0 : 2));
                state = close < 0 ? comment : normal;
                i = close < 0 ? end : int(close + 2);
                setFormat(start, i - start, muted);
                continue;
            }
            if (state == normal && ((slash && rest.startsWith(u"//")) || (!slash && ch == '#'))) {
                setFormat(i, end - i, muted);
                break;
            }
            if (state != normal || ch == '"' || ch == '\'' || (syntax == Syntax::script && ch == '`')) {
                const bool continuing = state != normal;
                if (!continuing) {
                    if (syntax == Syntax::python && rest.startsWith(u"\"\"\""))
                        state = tripleDouble;
                    else if (syntax == Syntax::python && rest.startsWith(u"'''"))
                        state = tripleSingle;
                    else if (ch == '`')
                        state = templateString;
                }
                const QChar quote = state == tripleDouble     ? '"'
                                    : state == tripleSingle   ? '\''
                                    : state == templateString ? '`'
                                                              : ch;
                const int width = state == tripleDouble || state == tripleSingle ? 3 : 1;
                if (!continuing)
                    i += width;
                while (i < end) {
                    if (line[i] == '\\') {
                        i = std::min(i + 2, end);
                    } else if (line[i] == quote &&
                               (width == 1 || (at(i + 1) == quote && at(i + 2) == quote))) {
                        i += width;
                        state = normal;
                        break;
                    } else {
                        ++i;
                    }
                }
                setFormat(start, i - start, nextToken(i) == ':' ? name : string);
                continue;
            }
            if (ch.isDigit()) {
                ++i;
                while (i < end && (line[i].isLetterOrNumber() || line[i] == '.' || line[i] == '_' ||
                                   ((line[i] == '+' || line[i] == '-') && line[i - 1].toLower() == 'e')))
                    ++i;
                setFormat(start, i - start, literal);
                continue;
            }
            if (ch.isLetter() || ch == '_' || ch == '$') {
                ++i;
                while (i < end && (line[i].isLetterOrNumber() || line[i] == '_' || line[i] == '$'))
                    ++i;
                const auto word = text.mid(start, i - start);
                if (keywords.contains(word))
                    setFormat(start, i - start, keyword);
                else if (word == "true" || word == "false" || word == "null" || word == "nullptr" ||
                         word == "True" || word == "False" || word == "None" || word == "undefined")
                    setFormat(start, i - start, literal);
                else if (nextToken(i) == '(' || nextToken(i) == ':' ||
                         (syntax == Syntax::config && nextToken(i) == '='))
                    setFormat(start, i - start, name);
                continue;
            }
            ++i;
        }
        setCurrentBlockState(state);
    }

  public:
    explicit Highlighter(QTextDocument* doc) : QSyntaxHighlighter(doc) {}

    void setTheme(bool dark) {
        keyword = QColor(dark ? "#c8abff" : "#7739ae");
        literal = QColor(dark ? "#ffb88a" : "#ac480d");
        string = QColor(dark ? "#85e3ba" : "#08724a");
        muted = QColor(dark ? "#9dafc7" : "#627186");
        name = QColor(dark ? "#86ccff" : "#115cb8");
        rehighlight();
    }

    void setSyntax(Syntax language) {
        syntax = language;
        QString words;
        if (syntax == Syntax::cpp || syntax == Syntax::script || syntax == Syntax::python)
            words =
                "if else for while break continue return class try catch finally throw async await "
                "import from as in yield switch case default static new this public private protected ";
        if (syntax == Syntax::cpp)
            words +=
                "include define pragma const constexpr consteval auto int long short signed unsigned "
                "float double bool void char namespace using template typename struct union enum "
                "virtual operator override final decltype delete explicit noexcept inline extern "
                "friend volatile sizeof typedef requires concept static_cast dynamic_cast "
                "reinterpret_cast";
        else if (syntax == Syntax::script)
            words += "let var const function export of instanceof typeof extends implements interface "
                     "type enum super get set delete void debugger readonly declare";
        else if (syntax == Syntax::python)
            words +=
                "def elif except raise pass with lambda and or not is assert global nonlocal del match";
        else if (syntax == Syntax::shell)
            words =
                "if then elif else fi for in do done while case esac function local export return exit";
        const auto list = words.split(' ', Qt::SkipEmptyParts);
        keywords = QSet<QString>(list.begin(), list.end());
    }
};

class CodeView final : public QPlainTextEdit {
    QWidget* gutter = new QWidget(this);
    Highlighter* highlighter = new Highlighter(document());

    void layoutGutter() {
        const int digits = std::max(2, int(QString::number(blockCount()).size()));
        const int width = digits * fontMetrics().horizontalAdvance('9') + 22;
        if (viewportMargins().left() != width)
            setViewportMargins(width, 0, 0, 0);
        const auto area = viewport()->geometry();
        gutter->setGeometry(area.x() - width, area.y(), width, area.height());
        gutter->update();
    }

    bool eventFilter(QObject* object, QEvent* event) override {
        if (object != gutter || event->type() != QEvent::Paint)
            return QPlainTextEdit::eventFilter(object, event);
        QPainter painter(gutter);
        painter.fillRect(gutter->rect(), palette().alternateBase());
        painter.setFont(font());
        auto ink = palette().text().color();
        ink.setAlpha(165);
        painter.setPen(ink);
        // Each logical block gets one number, even when it wraps across several visual lines.
        for (auto block = firstVisibleBlock(); block.isValid(); block = block.next()) {
            const int top = qRound(blockBoundingGeometry(block).translated(contentOffset()).top());
            if (top >= gutter->height())
                break;
            if (block.isVisible())
                painter.drawText(0, top, gutter->width() - 10, fontMetrics().height(),
                                 Qt::AlignRight | Qt::AlignVCenter,
                                 QString::number(block.blockNumber() + 1));
        }
        return true;
    }

    void resizeEvent(QResizeEvent* event) override {
        QPlainTextEdit::resizeEvent(event);
        layoutGutter();
    }

    void changeEvent(QEvent* event) override {
        QPlainTextEdit::changeEvent(event);
        if (event->type() == QEvent::PaletteChange)
            highlighter->setTheme(palette().base().color().lightness() < 128);
        if (event->type() == QEvent::FontChange) {
            setTabStopDistance(4 * fontMetrics().horizontalAdvance(' '));
            layoutGutter();
        }
    }

  public:
    CodeView() {
        setReadOnly(true);
        setUndoRedoEnabled(false);
        setFont(QFontDatabase::systemFont(QFontDatabase::FixedFont));
        setTabStopDistance(4 * fontMetrics().horizontalAdvance(' '));
        setLineWrapMode(NoWrap);
        setLayoutDirection(Qt::LeftToRight);
        gutter->installEventFilter(this);
        connect(this, &QPlainTextEdit::blockCountChanged, this, &CodeView::layoutGutter);
        connect(this, &QPlainTextEdit::updateRequest, this, [this] { gutter->update(); });
        highlighter->setTheme(palette().base().color().lightness() < 128);
        layoutGutter();
    }

    void load(const QString& text, const QString& filename) {
        highlighter->setSyntax(syntaxFor(filename));
        setPlainText(text);
        horizontalScrollBar()->setValue(0);
        verticalScrollBar()->setValue(0);
    }
};
} // namespace

QPlainTextEdit* codeView() { return new CodeView; }

void setCode(QPlainTextEdit* view, const QString& text, const QString& filename) {
    static_cast<CodeView*>(view)->load(text, filename);
}
} // namespace preen::gui
