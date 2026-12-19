#include "isf_library_dialog.h"

#include <QComboBox>
#include <QDesktopServices>
#include <QHBoxLayout>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QPixmap>
#include <QPointer>
#include <QPushButton>
#include <QUrl>
#include <QVBoxLayout>

#include "isf_library.h"

namespace prism::ui {

namespace {
constexpr int kIdRole = Qt::UserRole + 1;
QString kindLabel(const QString& kind) {
  return kind == QLatin1String("transition") ? QStringLiteral("MIX") : kind == QLatin1String("effect") ? QStringLiteral("FX") : QStringLiteral("GEN");
}
}  // namespace

IsfLibraryDialog::IsfLibraryDialog(QWidget* parent) : QDialog(parent) {
  setObjectName(QStringLiteral("isfLibrary"));
  setWindowTitle(tr("ISF Library"));
  resize(560, 640);
  auto* layout = new QVBoxLayout(this);
  query_ = new QLineEdit(this);
  query_->setPlaceholderText(tr("Search editor.isf.video (Enter)"));
  query_->setClearButtonEnabled(true);
  layout->addWidget(query_);
  auto* filters = new QHBoxLayout;
  sort_ = new QComboBox(this);
  for (auto [value, label] : {std::pair{"popular", tr("Most popular")}, {"newest", tr("Newest")}, {"title", tr("Title")}, {"relevance", tr("Best match")}})
    sort_->addItem(label, QString::fromLatin1(value));
  category_ = new QComboBox(this);
  category_->addItem(tr("All categories"), QString());
  for (const QString& category : IsfOnline::categories()) category_->addItem(category, category);
  kind_ = new QComboBox(this);
  for (auto [value, label] : {std::pair{"all", tr("All types")}, {"effect", tr("Effects")}, {"source", tr("Generators")}, {"transition", tr("Transitions")}})
    kind_->addItem(label, QString::fromLatin1(value));
  filters->addWidget(sort_);
  filters->addWidget(category_);
  filters->addWidget(kind_);
  layout->addLayout(filters);
  list_ = new QListWidget(this);
  list_->setIconSize(QSize(90, 63));
  list_->setUniformItemSizes(true);
  layout->addWidget(list_, 1);
  status_ = new QLabel(this);
  status_->setWordWrap(true);
  layout->addWidget(status_);
  auto* buttons = new QHBoxLayout;
  more_ = new QPushButton(tr("Load more"), this);
  open_ = new QPushButton(tr("Open on editor.isf.video"), this);
  install_ = new QPushButton(tr("Install"), this);
  install_->setDefault(false);
  auto* close = new QPushButton(tr("Close"), this);
  buttons->addWidget(more_);
  buttons->addStretch(1);
  buttons->addWidget(open_);
  buttons->addWidget(install_);
  buttons->addWidget(close);
  layout->addLayout(buttons);
  more_->setVisible(false);
  install_->setEnabled(false);
  open_->setEnabled(false);
  status_->setText(tr("Thousands of effects, generators and transitions shared on editor.isf.video. Each belongs to its author: check the credit before commercial use."));

  connect(query_, &QLineEdit::returnPressed, this, [this] { search(true); });
  connect(sort_, &QComboBox::activated, this, [this] { search(true); });
  connect(category_, &QComboBox::activated, this, [this] { search(true); });
  connect(kind_, &QComboBox::currentIndexChanged, this, &IsfLibraryDialog::refilter);
  connect(more_, &QPushButton::clicked, this, [this] { search(false); });
  connect(close, &QPushButton::clicked, this, &QDialog::accept);
  connect(list_, &QListWidget::currentRowChanged, this, [this](int row) {
    const bool valid = row >= 0 && row < static_cast<int>(items_.size());
    open_->setEnabled(valid);
    install_->setEnabled(valid && !IsfLibrary::instance().imported(QStringLiteral("isf:web-") + items_[row].id));
  });
  connect(list_, &QListWidget::itemDoubleClicked, this, [this] { install(list_->currentRow()); });
  connect(install_, &QPushButton::clicked, this, [this] { install(list_->currentRow()); });
  connect(open_, &QPushButton::clicked, this, [this] {
    const int row = list_->currentRow();
    if (row >= 0 && row < static_cast<int>(items_.size())) QDesktopServices::openUrl(QUrl(items_[row].link));
  });
}

void IsfLibraryDialog::search(bool reset) {
  if (loading_) return;
  loading_ = true;
  const int page = reset ? 0 : page_ + 1;
  status_->setText(tr("Loading…"));
  more_->setEnabled(false);
  IsfLibrary::instance().online().search(query_->text(), category_->currentData().toString(), sort_->currentData().toString(), page,
                                         [self = QPointer(this), reset](const IsfOnline::Page& result, const QString& error) {
    if (!self) return;
    self->loading_ = false;
    self->more_->setEnabled(true);
    if (!error.isEmpty()) { self->status_->setText(error); return; }
    if (reset) { self->items_.clear(); self->list_->clear(); }
    self->page_ = result.page;
    self->total_ = result.total;
    for (const IsfOnline::Item& item : result.items) self->show(item);
    self->more_->setVisible(result.more);
    self->status_->setText(tr("%n shader(s) on editor.isf.video. Each belongs to its author: check the credit before commercial use.", nullptr, result.total));
    self->refilter();
  });
}

void IsfLibraryDialog::show(const IsfOnline::Item& item) {
  items_.push_back(item);
  auto* row = new QListWidgetItem(list_);
  row->setData(kIdRole, item.id);
  row->setToolTip(item.description.isEmpty() ? item.title : item.description);
  const int index = static_cast<int>(items_.size()) - 1;
  refreshRow(index);
  if (!item.cloud.isEmpty())
    IsfLibrary::instance().online().thumbnail(item.cloud, [self = QPointer(this), id = item.id](const QByteArray& image) {
      if (!self || image.isEmpty()) return;
      QPixmap pixmap;
      if (!pixmap.loadFromData(image)) return;
      for (int i = 0; i < self->list_->count(); ++i)
        if (self->list_->item(i)->data(kIdRole).toString() == id) self->list_->item(i)->setIcon(QIcon(pixmap));
    });
}

void IsfLibraryDialog::refreshRow(int index) {
  const IsfOnline::Item& item = items_[index];
  QListWidgetItem* row = list_->item(index);
  QString line = QStringLiteral("[%1] %2").arg(kindLabel(item.kind), item.title);
  QStringList meta;
  if (!item.author.isEmpty()) meta << item.author;
  if (item.stars) meta << QStringLiteral("★ %1").arg(item.stars);
  if (IsfLibrary::instance().imported(QStringLiteral("isf:web-") + item.id)) meta << tr("Installed");
  else if (item.kind == QLatin1String("transition")) meta << tr("transition");
  if (!meta.isEmpty()) line += QStringLiteral("\n") + meta.join(QStringLiteral(" · "));
  row->setText(line);
}

void IsfLibraryDialog::refilter() {
  const QString kind = kind_->currentData().toString();
  for (int i = 0; i < list_->count() && i < static_cast<int>(items_.size()); ++i) list_->item(i)->setHidden(kind != QLatin1String("all") && items_[i].kind != kind);
}

void IsfLibraryDialog::install(int row) {
  if (row < 0 || row >= static_cast<int>(items_.size())) return;
  const IsfOnline::Item item = items_[row];
  install_->setEnabled(false);
  ++pending_;
  status_->setText(tr("Installing %1…").arg(item.title));
  IsfLibrary::instance().installOnline(item.id, [self = QPointer(this), row, item](const IsfLibrary::Result& result) {
    if (!self) return;
    --self->pending_;
    if (!result.error.isEmpty()) { self->status_->setText(tr("%1: %2").arg(item.title, result.error)); return; }
    QString message = result.kind == QLatin1String("transition") ? tr("Installed %1: choose it as a blend mode, clip transition or crossfader blend.").arg(item.title)
                                                                : tr("Installed %1: it is in the %2 browser now.").arg(item.title, result.kind == QLatin1String("source") ? tr("source") : tr("effect"));
    if (!result.warnings.isEmpty()) message += QLatin1Char(' ') + result.warnings.first();
    self->status_->setText(message);
    if (row < static_cast<int>(self->items_.size()) && self->items_[row].id == item.id) self->refreshRow(row);
    emit self->installed(result.id);
  });
}

}  // namespace prism::ui
