// Short messages in the top right corner of the window, like the Electron
// UI's toasts: each key is shown once until it is cleared.
#pragma once

#include <QLabel>
#include <QSet>
#include <QWidget>

namespace prism::ui {

class Toasts : public QWidget {
  Q_OBJECT

 public:
  explicit Toasts(QWidget* parent);
  // Shows `message` unless `key` was already shown; hides it after `ms`.
  void post(const QString& key, const QString& message, int ms = 5000);
  void forget(const QString& key) { shown_.remove(key); }
  QStringList visibleMessages() const;

 protected:
  bool eventFilter(QObject* watched, QEvent* event) override;

 private:
  void place();
  QSet<QString> shown_;
};

}  // namespace prism::ui
