#include "ui.hpp"
namespace preen::gui {
QString bytes(std::uint64_t size) { return q(format_bytes(size)); }

bool confirm(QWidget* parent, QString title, QString details) {
    QDialog dialog(parent);
    dialog.setWindowTitle(title);
    dialog.resize(630, 430);
    auto layout = new QVBoxLayout(&dialog);
    auto heading = new QLabel(title);
    heading->setTextFormat(Qt::PlainText);
    heading->setWordWrap(true);
    layout->addWidget(heading);
    auto review = new QPlainTextEdit;
    review->setReadOnly(true);
    review->setPlainText(details);
    layout->addWidget(review);
    auto buttons = new QDialogButtonBox;
    auto cancel = buttons->addButton(t("Cancel", "取消"), QDialogButtonBox::RejectRole);
    auto accept = buttons->addButton(t("Confirm", "确认执行"), QDialogButtonBox::AcceptRole);
    accept->setObjectName("danger");
    accept->setAutoDefault(false);
    cancel->setDefault(true);
    cancel->setFocus();
    layout->addWidget(buttons);
    QObject::connect(buttons, &QDialogButtonBox::accepted, &dialog, &QDialog::accept);
    QObject::connect(buttons, &QDialogButtonBox::rejected, &dialog, &QDialog::reject);
    return dialog.exec() == QDialog::Accepted;
}

} // namespace preen::gui
