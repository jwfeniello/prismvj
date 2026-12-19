#include "toasts.h"

#include <QEvent>
#include <QTimer>
#include <QVBoxLayout>

namespace prism::ui {

Toasts::Toasts(QWidget* parent) : QWidget(parent) {
  setObjectName(QStringLiteral("toasts"));
  setAttribute(Qt::WA_TransparentForMouseEvents);
  auto* layout = new QVBoxLayout(this);
  layout->setContentsMargins(0, 0, 0, 0);
  layout->setSpacing(6);
  layout->addStretch(1);
  parent->installEventFilter(this);
  place();
}

void Toasts::post(const QString& key, const QString& message, int ms) {
  if (shown_.contains(key)) return;
  shown_.insert(key);
  auto* toast = new QLabel(message, this);
  toast->setObjectName(QStringLiteral("toast"));
  toast->setWordWrap(true);
  toast->setStyleSheet(QStringLiteral("QLabel { background: rgba(30, 32, 38, 235); color: #f0f0f4; border: 1px solid #5a5f6e; border-radius: 6px; padding: 8px 10px; }"));
  static_cast<QVBoxLayout*>(layout())->insertWidget(0, toast);
  QWidget::show();
  raise();
  place();
  QTimer::singleShot(ms, toast, [toast] { toast->deleteLater(); });
}

QStringList Toasts::visibleMessages() const {
  QStringList out;
  for (const QLabel* label : findChildren<QLabel*>(QStringLiteral("toast"))) out << label->text();
  return out;
}

bool Toasts::eventFilter(QObject* watched, QEvent* event) {
  if (watched == parent() && (event->type() == QEvent::Resize || event->type() == QEvent::Show)) place();
  return QWidget::eventFilter(watched, event);
}

void Toasts::place() {
  auto* host = parentWidget();
  if (!host) return;
  const int width = std::min(360, std::max(200, host->width() / 3));
  setGeometry(host->width() - width - 12, 12, width, std::max(0, host->height() / 2));
}

}  // namespace prism::ui
