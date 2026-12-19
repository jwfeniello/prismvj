#include "output_editor.h"

#include <QCheckBox>
#include <QComboBox>
#include <QDoubleSpinBox>
#include <QFile>
#include <QFileDialog>
#include <QFormLayout>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QInputDialog>
#include <QLabel>
#include <QLineEdit>
#include <QPushButton>
#include <QScrollArea>
#include <QSettings>
#include <QSpinBox>
#include <QSplitter>
#include <QTabBar>
#include <QToolButton>
#include <QTreeWidget>
#include <QVBoxLayout>

#include <algorithm>
#include <cmath>
#include <functional>

#include "output/geometry.h"
#include "output/geometry_json.h"
#include "output/output_model.h"
#include "output_json.h"
#include "preferences.h"

namespace prism::ui {

namespace {
using json::Array;
using json::Object;
using json::Value;

using namespace outputjson;

constexpr int kMaxScreens = 16, kMaxSlices = 256, kMaxMasks = 32, kMaxWarp = 16, kMaxDimension = 16384;
}  // namespace

// ---------------------------------------------------------------- editor

OutputEditor::OutputEditor(QWidget* parent) : QDialog(parent) {
  setObjectName(QStringLiteral("outputEditor"));
  setWindowTitle(tr("Advanced Output"));
  resize(1180, 720);
  auto* layout = new QVBoxLayout(this);
  // Toolbar: items, history, presets, files, outputs.
  auto* bar = new QHBoxLayout;
  const auto button = [&](const QString& label, const QString& tip, auto slot) {
    auto* b = new QToolButton(this);
    b->setText(label);
    b->setToolTip(tip);
    connect(b, &QToolButton::clicked, this, slot);
    bar->addWidget(b);
    return b;
  };
  button(tr("+ Screen"), tr("Add a screen"), [this] { addScreen(); });
  button(tr("+ Slice"), tr("Add a slice"), [this] { addSlice(); });
  button(tr("+ Polygon"), tr("Add a polygon slice"), [this] { addPolygon(); });
  button(tr("+ Mask"), tr("Add a mask"), [this] { addMask(); });
  button(tr("Duplicate"), tr("Duplicate the selection"), [this] { duplicateSelection(); });
  button(tr("Delete"), tr("Delete the selection (the screen when nothing is selected)"), [this] { deleteSelection(); });
  button(QStringLiteral("↑"), tr("Move up"), [this] { moveSelection(-1); });
  button(QStringLiteral("↓"), tr("Move down"), [this] { moveSelection(1); });
  bar->addSpacing(12);
  button(tr("Undo"), tr("Undo"), [this] { undo(); });
  button(tr("Redo"), tr("Redo"), [this] { redo(); });
  bar->addSpacing(12);
  presetBox_ = new QComboBox(this);
  presetBox_->setMinimumWidth(140);
  presetBox_->setPlaceholderText(tr("Presets"));
  bar->addWidget(presetBox_);
  button(tr("Load"), tr("Load the preset"), [this] { if (presetBox_->currentIndex() >= 0) loadPreset(presetBox_->currentText()); });
  button(tr("Save…"), tr("Save the setup as a preset"), [this] {
    bool ok = false;
    const QString name = QInputDialog::getText(this, tr("Save preset"), tr("Name"), QLineEdit::Normal, presetBox_->currentText(), &ok).trimmed();
    if (ok && !name.isEmpty()) savePreset(name);
  });
  button(tr("Remove"), tr("Remove the preset"), [this] { if (presetBox_->currentIndex() >= 0) deletePreset(presetBox_->currentText()); });
  bar->addSpacing(12);
  button(tr("Import…"), tr("Import a setup (.json)"), [this] {
    const QString path = QFileDialog::getOpenFileName(this, tr("Import output setup"), QString(), tr("Output setups (*.json)"), nullptr,
                                                      nativeDialogsAllowed() ? QFileDialog::Options() : QFileDialog::DontUseNativeDialog);
    QString error;
    if (!path.isEmpty() && !importFile(path, &error)) hint_->setText(error);
  });
  button(tr("Export…"), tr("Export the setup (.json)"), [this] {
    const QString path = QFileDialog::getSaveFileName(this, tr("Export output setup"), QStringLiteral("output-setup.json"), tr("Output setups (*.json)"), nullptr,
                                                      nativeDialogsAllowed() ? QFileDialog::Options() : QFileDialog::DontUseNativeDialog);
    QString error;
    if (!path.isEmpty() && !exportFile(path, &error)) hint_->setText(error);
  });
  bar->addStretch(1);
  outputsOn_ = new QCheckBox(tr("Outputs on"), this);
  outputsOn_->setToolTip(tr("Render every enabled screen to its device"));
  testCard_ = new QCheckBox(tr("Test card"), this);
  identify_ = new QCheckBox(tr("Identify"), this);
  showFps_ = new QCheckBox(tr("FPS"), this);
  for (QCheckBox* box : {outputsOn_, testCard_, identify_, showFps_}) bar->addWidget(box);
  connect(outputsOn_, &QCheckBox::toggled, this, &OutputEditor::outputsToggled);
  for (QCheckBox* box : {testCard_, identify_, showFps_})
    connect(box, &QCheckBox::toggled, this, [this] {
      emit optionsChanged(Object{{"testCard", testCard_->isChecked()}, {"identify", identify_->isChecked()}, {"showFPS", showFps_->isChecked()}, {"showInfo", false}});
    });
  layout->addLayout(bar);

  auto* split = new QSplitter(this);
  tree_ = new QTreeWidget(split);
  tree_->setHeaderHidden(true);
  tree_->setMinimumWidth(200);
  auto* centre = new QWidget(split);
  auto* centreLayout = new QVBoxLayout(centre);
  centreLayout->setContentsMargins(0, 0, 0, 0);
  tabs_ = new QTabBar(centre);
  tabs_->addTab(tr("Input Selection"));
  tabs_->addTab(tr("Output Transformation"));
  auto* tools = new QHBoxLayout;
  tools->addWidget(tabs_);
  tools->addStretch(1);
  const auto tool = [&](const QString& label, const QString& tip, bool checkable) {
    auto* b = new QToolButton(centre);
    b->setText(label);
    b->setToolTip(tip);
    b->setCheckable(checkable);
    tools->addWidget(b);
    return b;
  };
  transformMode_ = tool(tr("Transform"), tr("Move, scale and rotate the selection"), true);
  pointsMode_ = tool(tr("Edit points"), tr("Move corner pins, warp points, polygon and mask points"), true);
  connect(transformMode_, &QToolButton::clicked, this, [this] { setMode(QStringLiteral("transform")); });
  connect(pointsMode_, &QToolButton::clicked, this, [this] { setMode(QStringLiteral("points")); });
  transformMode_->setChecked(true);
  snap_ = tool(tr("Snap"), tr("Snap to edges and centres (hold Ctrl to move freely)"), true);
  snap_->setChecked(true);
  connect(tool(tr("Draw"), tr("Draw a polygon slice (Input Selection) or a mask (Output Transformation)"), false), &QToolButton::clicked, this, [this] { stage_->startDrawing(); });
  connect(tool(tr("Fit"), tr("Fit the stage to the window (the wheel zooms, the middle button moves it)"), false), &QToolButton::clicked, this, [this] { stage_->resetView(); });
  centreLayout->addLayout(tools);
  stage_ = new OutputStage(this);
  stage_->setParent(centre);
  centreLayout->addWidget(stage_, 1);
  hint_ = new QLabel(centre);
  hint_->setWordWrap(true);
  centreLayout->addWidget(hint_);
  auto* scroll = new QScrollArea(split);
  scroll->setWidgetResizable(true);
  scroll->setFrameShape(QFrame::NoFrame);
  scroll->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
  scroll->setMinimumWidth(310);
  properties_ = new QWidget(scroll);
  new QVBoxLayout(properties_);
  scroll->setWidget(properties_);
  split->setStretchFactor(1, 1);
  layout->addWidget(split, 1);
  connect(tabs_, &QTabBar::currentChanged, this, [this] {
    if (stage_->drawing()) stage_->cancelDrawing();
    stage_->clearActivePoint();
    if (!others_.empty()) rebuildProperties();
    hint_->setText(tab() == QLatin1String("input") ? tr("Drag a slice to choose what it shows; drag its corners to resize.") : tr("Use Edit points to fit corners and warp points to the projection surface."));
  });
  connect(tree_, &QTreeWidget::currentItemChanged, this, [this](QTreeWidgetItem* item) {
    if (rebuilding_ || !item) return;
    select(item->data(0, Qt::UserRole).toInt(), item->data(0, Qt::UserRole + 1).toString(), item->data(0, Qt::UserRole + 2).toInt());
  });
  presetBox_->addItems(presets());
  setConfig(Value());
}

void OutputEditor::setContext(const Context& context) {
  context_ = context;
  normalize();
  rebuildTree();
  rebuildProperties();
  stage_->update();
}

void OutputEditor::setConfig(const Value& config) {
  config_ = config.isNull() ? Value() : fresh(config);
  normalize();
  if (selection_.screen >= count(config_.find("screens"))) selection_ = {};
  others_.clear();
  stage_->resetGroupAngle();
  rebuildTree();
  rebuildProperties();
  stage_->update();
}

void OutputEditor::setDisplays(const json::Array& displays) {
  if (json::serialize(Value(displays)) == json::serialize(Value(context_.displays))) return;
  context_.displays = displays;
  rebuildProperties();
}

QString OutputEditor::screenId(int index) {
  const Value* screen = screenValue(index);
  return screen ? str(screen->find("id")) : QString();
}

void OutputEditor::setScreenPreview(const QString& screenId, const QImage& image) {
  previewScreen_ = screenId;
  screenPreview_ = image;
  if (tab() == QLatin1String("output")) stage_->update();
}

const QImage* OutputEditor::screenPreview() {
  return !screenPreview_.isNull() && previewScreen_ == screenId(selection_.screen) ? &screenPreview_ : nullptr;
}

void OutputEditor::setPreview(const QImage& image) {
  preview_ = image;
  if (tab() == QLatin1String("input")) stage_->update();
}

void OutputEditor::normalize() {
  const Value options = Object{{"compositionWidth", context_.compositionWidth}, {"compositionHeight", context_.compositionHeight}};
  try {
    config_ = fresh(output::normalizeOutputConfig(config_, options));
  } catch (const std::exception& problem) {
    hint_->setText(QString::fromUtf8(problem.what()));
    config_ = fresh(output::normalizeOutputConfig(Value(), options));
  }
}

json::Value* OutputEditor::screenValue(int index) { return element(member(&config_, "screens"), index); }

json::Value* OutputEditor::selectedItem() {
  Value* screen = screenValue(selection_.screen);
  if (selection_.kind == QLatin1String("slice")) return element(member(screen, "slices"), selection_.index);
  if (selection_.kind == QLatin1String("mask")) return element(member(screen, "masks"), selection_.index);
  return nullptr;
}

json::Value OutputEditor::screenContext(int index) const {
  const Value* screens = config_.find("screens");
  const Value* screen = screens && index < count(screens) ? &screens->asArray()[static_cast<std::size_t>(index)] : nullptr;
  const Value* device = screen ? screen->find("device") : nullptr;
  return Object{{"compositionWidth", context_.compositionWidth}, {"compositionHeight", context_.compositionHeight},
                {"screenWidth", num(device ? device->find("width") : nullptr, context_.compositionWidth)},
                {"screenHeight", num(device ? device->find("height") : nullptr, context_.compositionHeight)}};
}

void OutputEditor::select(int screen, const QString& kind, int index) {
  selection_ = {std::clamp(screen, 0, std::max(0, count(config_.find("screens")) - 1)), kind, kind == QLatin1String("screen") ? -1 : index};
  if (!selectedItem()) selection_ = {selection_.screen, QStringLiteral("screen"), -1};
  others_.clear();
  stage_->clearActivePoint();
  if (selection_.kind == QLatin1String("mask")) setTab(QStringLiteral("output"));
  rebuildTree();
  rebuildProperties();
  stage_->update();
}

json::Value* OutputEditor::itemValue(const OutputItem& item) {
  return element(member(screenValue(selection_.screen), item.kind == QLatin1String("slice") ? "slices" : "masks"), item.index);
}

std::vector<OutputItem> OutputEditor::selectedItems() const {
  std::vector<OutputItem> out = others_;
  if (selection_.kind != QLatin1String("screen")) out.push_back({selection_.kind, selection_.index});
  return out;
}

void OutputEditor::selectItems(const std::vector<OutputItem>& items) {
  if (items.empty()) { select(selection_.screen, QStringLiteral("screen"), -1); return; }
  const std::vector<OutputItem> others(items.begin(), items.end() - 1);
  select(selection_.screen, items.back().kind, items.back().index);
  if (others.empty()) return;
  others_ = others;
  refresh();
}

void OutputEditor::toggleItem(const OutputItem& item) {
  auto items = selectedItems();
  const auto found = std::find(items.begin(), items.end(), item);
  if (found == items.end()) items.push_back(item);
  else items.erase(found);
  selectItems(items);
}

void OutputEditor::refresh() {
  rebuildTree();
  rebuildProperties();
  stage_->update();
}

void OutputEditor::setMode(const QString& mode) {
  mode_ = mode == QLatin1String("points") ? mode : QStringLiteral("transform");
  transformMode_->setChecked(mode_ == QLatin1String("transform"));
  pointsMode_->setChecked(mode_ == QLatin1String("points"));
  stage_->clearActivePoint();
}

bool OutputEditor::snapping() const { return snap_->isChecked(); }
void OutputEditor::setSnapping(bool on) { snap_->setChecked(on); }
void OutputEditor::setHint(const QString& text) { hint_->setText(text); }

QString OutputEditor::tab() const { return tabs_->currentIndex() == 0 ? QStringLiteral("input") : QStringLiteral("output"); }
void OutputEditor::setTab(const QString& tab) { tabs_->setCurrentIndex(tab == QLatin1String("input") ? 0 : 1); }

void OutputEditor::checkpoint() {
  undo_.push_back(json::serialize(config_));
  if (undo_.size() > 100) undo_.erase(undo_.begin());
  redo_.clear();
}

void OutputEditor::changed(bool structure) {
  normalize();
  if (!selectedItem() && selection_.kind != QLatin1String("screen")) selection_ = {std::min(selection_.screen, count(config_.find("screens")) - 1), QStringLiteral("screen"), -1};
  std::erase_if(others_, [this](const OutputItem& item) { return !itemValue(item); });
  if (selection_.kind == QLatin1String("screen")) others_.clear();
  if (structure) refresh();
  stage_->update();
  emit configChanged(config_);
}

void OutputEditor::restore(const std::string& snapshot) {
  // The same items stay selected, wherever they are now.
  std::vector<std::string> ids;
  for (const OutputItem& item : selectedItems()) if (const Value* value = itemValue(item)) ids.push_back(value->find("id")->asString());
  config_ = json::parse(snapshot);
  normalize();
  selection_.screen = std::min(selection_.screen, count(config_.find("screens")) - 1);
  std::vector<OutputItem> items;
  for (const std::string& id : ids)
    for (const char* list : {"slices", "masks"}) {
      const Value* values = screenValue(selection_.screen)->find(list);
      for (int i = 0; i < count(values); ++i)
        if (values->asArray()[static_cast<std::size_t>(i)].find("id")->asString() == id) items.push_back({list == std::string("slices") ? QStringLiteral("slice") : QStringLiteral("mask"), i});
    }
  selection_ = {selection_.screen, items.empty() ? QStringLiteral("screen") : items.back().kind, items.empty() ? -1 : items.back().index};
  others_.clear();
  if (!items.empty()) others_.assign(items.begin(), items.end() - 1);
  stage_->clearActivePoint();
  stage_->resetGroupAngle();
  changed(true);
}

void OutputEditor::undo() {
  if (undo_.empty()) return;
  redo_.push_back(json::serialize(config_));
  const std::string snapshot = undo_.back();
  undo_.pop_back();
  restore(snapshot);
}

void OutputEditor::redo() {
  if (redo_.empty()) return;
  undo_.push_back(json::serialize(config_));
  const std::string snapshot = redo_.back();
  redo_.pop_back();
  restore(snapshot);
}

void OutputEditor::addScreen() {
  Array* screens = json::mutableArray(*member(&config_, "screens"));
  if (static_cast<int>(screens->size()) >= kMaxScreens) { hint_->setText(tr("A setup is limited to %1 screens.").arg(kMaxScreens)); return; }
  others_.clear();
  checkpoint();
  const Value ctx = Object{{"compositionWidth", context_.compositionWidth}, {"compositionHeight", context_.compositionHeight}};
  screens->push_back(fresh(output::createScreen(Object{{"name", "Screen " + std::to_string(screens->size() + 1)}}, ctx)));
  selection_ = {static_cast<int>(screens->size()) - 1, QStringLiteral("slice"), 0};
  changed(true);
}

void OutputEditor::addSlice() {
  Array* slices = json::mutableArray(*member(screenValue(selection_.screen), "slices"));
  if (static_cast<int>(slices->size()) >= kMaxSlices) { hint_->setText(tr("A screen is limited to %1 slices.").arg(kMaxSlices)); return; }
  others_.clear();
  checkpoint();
  slices->insert(slices->begin(), fresh(output::createSlice(Object{{"name", "Slice " + std::to_string(slices->size() + 1)}}, screenContext(selection_.screen))));
  selection_ = {selection_.screen, QStringLiteral("slice"), 0};
  changed(true);
}

void OutputEditor::addPolygon(const Value& drawn) {
  Array* slices = json::mutableArray(*member(screenValue(selection_.screen), "slices"));
  if (static_cast<int>(slices->size()) >= kMaxSlices) return;
  others_.clear();
  checkpoint();
  const double w = context_.compositionWidth, h = context_.compositionHeight;
  const Value outline = drawn.isArray() ? drawn : output::shapePoints("triangle", Object{{"x", w * 0.3}, {"y", h * 0.25}, {"width", w * 0.4}, {"height", h * 0.5}});
  slices->insert(slices->begin(), fresh(output::createPolygonSlice(Object{{"name", "Polygon " + std::to_string(slices->size() + 1)}, {"input", Object{{"points", outline}}}},
                                                                   screenContext(selection_.screen))));
  selection_ = {selection_.screen, QStringLiteral("slice"), 0};
  changed(true);
}

void OutputEditor::addMask(const QString& shape, const Value& drawn) {
  Array* masks = json::mutableArray(*member(screenValue(selection_.screen), "masks"));
  if (static_cast<int>(masks->size()) >= kMaxMasks) { hint_->setText(tr("A screen is limited to %1 masks.").arg(kMaxMasks)); return; }
  others_.clear();
  checkpoint();
  Object options{{"name", "Mask " + std::to_string(masks->size() + 1)}};
  if (drawn.isArray()) options["points"] = drawn;
  else options["shape"] = shape.toStdString();
  masks->insert(masks->begin(), fresh(output::createMask(options, screenContext(selection_.screen))));
  selection_ = {selection_.screen, QStringLiteral("mask"), 0};
  setTab(QStringLiteral("output"));
  changed(true);
}

// Copies go in front of their originals and become the selection.
void OutputEditor::duplicateSelection() {
  auto items = selectedItems();
  if (items.empty()) return;
  std::stable_sort(items.begin(), items.end(), [](const OutputItem& a, const OutputItem& b) { return a.index < b.index; });
  checkpoint();
  std::vector<OutputItem> copies;
  for (const char* key : {"slices", "masks"}) {
    const bool slice = key == std::string("slices");
    const QString kind = slice ? QStringLiteral("slice") : QStringLiteral("mask");
    Array* list = json::mutableArray(*member(screenValue(selection_.screen), key));
    int added = 0;
    for (const OutputItem& item : items) {
      if (item.kind != kind || static_cast<int>(list->size()) >= (slice ? kMaxSlices : kMaxMasks)) continue;
      const int at = item.index + added;
      const Value& original = (*list)[static_cast<std::size_t>(at)];
      Value copy = slice ? fresh(output::duplicateSlice(original, screenContext(selection_.screen))) : fresh(original);
      if (!slice) {
        set(&copy, "id", output::uid("mask"));
        set(&copy, "name", (str(original.find("name")) + tr(" copy")).left(128).toStdString());
      }
      list->insert(list->begin() + at, copy);
      copies.push_back({kind, at});
      ++added;
    }
  }
  if (!copies.empty()) {
    others_.assign(copies.begin(), copies.end() - 1);
    selection_ = {selection_.screen, copies.back().kind, copies.back().index};
  }
  changed(true);
}

void OutputEditor::deleteSelection() {
  if (selection_.kind == QLatin1String("screen")) {
    Array* screens = json::mutableArray(*member(&config_, "screens"));
    if (screens->size() <= 1) return;
    checkpoint();
    screens->erase(screens->begin() + selection_.screen);
    selection_ = {std::max(0, selection_.screen - 1), QStringLiteral("screen"), -1};
    changed(true);
    return;
  }
  auto items = selectedItems();
  std::sort(items.begin(), items.end(), [](const OutputItem& a, const OutputItem& b) { return a.index > b.index; });
  checkpoint();
  for (const OutputItem& item : items) {
    Array* list = json::mutableArray(*member(screenValue(selection_.screen), item.kind == QLatin1String("slice") ? "slices" : "masks"));
    list->erase(list->begin() + item.index);
  }
  others_.clear();
  selection_ = {selection_.screen, QStringLiteral("screen"), -1};
  stage_->clearActivePoint();
  changed(true);
}

void OutputEditor::moveSelection(int delta) {
  others_.clear();
  if (selection_.kind == QLatin1String("screen")) {
    Array* screens = json::mutableArray(*member(&config_, "screens"));
    const int to = selection_.screen + delta;
    if (to < 0 || to >= static_cast<int>(screens->size())) return;
    checkpoint();
    std::swap((*screens)[static_cast<std::size_t>(selection_.screen)], (*screens)[static_cast<std::size_t>(to)]);
    selection_.screen = to;
    changed(true);
    return;
  }
  Array* list = json::mutableArray(*member(screenValue(selection_.screen), selection_.kind == QLatin1String("slice") ? "slices" : "masks"));
  const int to = selection_.index + delta;
  if (to < 0 || to >= static_cast<int>(list->size())) return;
  checkpoint();
  std::swap((*list)[static_cast<std::size_t>(selection_.index)], (*list)[static_cast<std::size_t>(to)]);
  selection_.index = to;
  changed(true);
}

// matchInputShape (outputToInput) and matchOutputShape of editor.js.
void OutputEditor::matchSelection(bool outputToInput) {
  Value* slice = selection_.kind == QLatin1String("slice") ? selectedItem() : nullptr;
  if (!slice) return;
  checkpoint();
  const Value ctx = screenContext(selection_.screen);
  const double cw = context_.compositionWidth, ch = context_.compositionHeight, sw = num(ctx.find("screenWidth")), sh = num(ctx.find("screenHeight"));
  Value* input = member(slice, "input");
  Value* outputValue = member(slice, "output");
  const bool polygon = str(slice->find("type")) == QLatin1String("polygon");
  const auto scaled = [](const Value* list, double fx, double fy) {
    Array out;
    for (const Value& p : list->asArray()) out.push_back(Object{{"x", num(p.find("x")) * fx}, {"y", num(p.find("y")) * fy}});
    return Value(out);
  };
  if (outputToInput) {
    const double fx = sw / cw, fy = sh / ch;
    if (polygon) {
      set(outputValue, "points", scaled(input->find("points"), fx, fy));
      set(outputValue, "corners", fresh(output::rectCorners(output::boundsOf(*outputValue->find("points")))));
    } else {
      const Value corners = output::rectCorners(*input->find("rect"));
      set(outputValue, "corners", scaled(&corners, fx, fy));
      const Value* warp = outputValue->find("warp");
      const int cols = static_cast<int>(num(warp->find("cols"), 2)), rows = static_cast<int>(num(warp->find("rows"), 2));
      set(outputValue, "warp", Object{{"mode", *warp->find("mode")}, {"cols", cols}, {"rows", rows}, {"points", fresh(output::identityWarpPoints(cols, rows))}});
    }
  } else {
    const double fx = cw / sw, fy = ch / sh;
    if (polygon) {
      set(input, "points", scaled(outputValue->find("points"), fx, fy));
      set(input, "rect", fresh(output::boundsOf(*input->find("points"))));
    } else {
      const output::Rect b = output::polygonBounds(points(outputValue->find("corners")));
      set(input, "rect", Object{{"x", b.x * fx}, {"y", b.y * fy}, {"width", std::max(1.0, b.width * fx)}, {"height", std::max(1.0, b.height * fy)}});
      set(input, "rotation", 0);
    }
  }
  changed(true);
}

QStringList OutputEditor::presets() const {
  Value all;
  try { all = json::parse(QSettings().value(QStringLiteral("output/presets"), QStringLiteral("{}")).toString().toStdString()); } catch (...) {}
  QStringList names;
  if (all.isObject()) for (const auto& [name, value] : all.asObject()) names << QString::fromStdString(name);
  return names;
}

void OutputEditor::savePreset(const QString& name) {
  Value all;
  try { all = json::parse(QSettings().value(QStringLiteral("output/presets"), QStringLiteral("{}")).toString().toStdString()); } catch (...) {}
  Object presets = all.isObject() ? all.asObject() : Object{};
  Value config = fresh(config_);
  set(&config, "preset", name.left(128).toStdString());
  presets[name.left(80).toStdString()] = config;
  QSettings().setValue(QStringLiteral("output/presets"), QString::fromStdString(json::serialize(Value(presets))));
  presetBox_->clear();
  presetBox_->addItems(this->presets());
  presetBox_->setCurrentText(name.left(80));
}

bool OutputEditor::loadPreset(const QString& name) {
  Value all;
  try { all = json::parse(QSettings().value(QStringLiteral("output/presets"), QStringLiteral("{}")).toString().toStdString()); } catch (...) { return false; }
  const Value* preset = all.isObject() ? all.find(name.toStdString()) : nullptr;
  if (!preset) return false;
  checkpoint();
  config_ = fresh(*preset);
  selection_ = {};
  changed(true);
  return true;
}

void OutputEditor::deletePreset(const QString& name) {
  Value all;
  try { all = json::parse(QSettings().value(QStringLiteral("output/presets"), QStringLiteral("{}")).toString().toStdString()); } catch (...) { return; }
  if (!all.isObject()) return;
  Object presets = all.asObject();
  presets.erase(name.toStdString());
  QSettings().setValue(QStringLiteral("output/presets"), QString::fromStdString(json::serialize(Value(presets))));
  presetBox_->clear();
  presetBox_->addItems(this->presets());
}

bool OutputEditor::exportFile(const QString& path, QString* error) const {
  QFile file(path);
  if (!file.open(QIODevice::WriteOnly | QIODevice::Truncate)) { if (error) *error = file.errorString(); return false; }
  const QByteArray bytes = QByteArray::fromStdString(json::serialize(config_));
  if (file.write(bytes) != bytes.size()) { if (error) *error = file.errorString(); return false; }
  return true;
}

bool OutputEditor::importFile(const QString& path, QString* error) {
  QFile file(path);
  if (!file.open(QIODevice::ReadOnly) || file.size() > 16 * 1024 * 1024) { if (error) *error = tr("Cannot read %1.").arg(path); return false; }
  try {
    const Value raw = json::parse(file.readAll().toStdString());
    const Value options = Object{{"compositionWidth", context_.compositionWidth}, {"compositionHeight", context_.compositionHeight}};
    const Value normalized = output::normalizeOutputConfig(raw, options);  // throws on a broken file
    checkpoint();
    config_ = fresh(normalized);
  } catch (const std::exception& problem) {
    if (error) *error = tr("Not an output setup: %1").arg(QString::fromUtf8(problem.what()));
    return false;
  }
  selection_ = {};
  changed(true);
  return true;
}

void OutputEditor::rebuildTree() {
  rebuilding_ = true;
  tree_->clear();
  const Value* screens = config_.find("screens");
  QTreeWidgetItem* current = nullptr;
  for (int s = 0; s < count(screens); ++s) {
    const Value& screen = screens->asArray()[static_cast<std::size_t>(s)];
    const Value* device = screen.find("device");
    const QString type = str(device->find("type"));
    auto* top = new QTreeWidgetItem(tree_, {QStringLiteral("%1  (%2, %3×%4)").arg(str(screen.find("name")), type).arg(num(device->find("width"))).arg(num(device->find("height")))});
    top->setData(0, Qt::UserRole, s);
    top->setData(0, Qt::UserRole + 1, QStringLiteral("screen"));
    if (!flag(screen.find("enabled"))) top->setForeground(0, palette().placeholderText());
    if (s == selection_.screen && selection_.kind == QLatin1String("screen")) current = top;
    for (const char* kind : {"slices", "masks"}) {
      const Value* list = screen.find(kind);
      for (int i = 0; i < count(list); ++i) {
        const Value& item = list->asArray()[static_cast<std::size_t>(i)];
        const bool slice = kind == std::string("slices");
        auto* row = new QTreeWidgetItem(top, {(slice ? QString() : tr("Mask: ")) + str(item.find("name"))});
        row->setData(0, Qt::UserRole, s);
        row->setData(0, Qt::UserRole + 1, slice ? QStringLiteral("slice") : QStringLiteral("mask"));
        row->setData(0, Qt::UserRole + 2, i);
        if (slice) row->setForeground(0, QColor(QString::fromLatin1(kColors[i % 8])).darker(140));
        if (!flag(item.find("enabled"))) row->setForeground(0, palette().placeholderText());
        if (s == selection_.screen && std::find(others_.begin(), others_.end(), OutputItem{slice ? QStringLiteral("slice") : QStringLiteral("mask"), i}) != others_.end()) {
          QFont font = row->font(0);
          font.setBold(true);
          row->setFont(0, font);
        }
        if (s == selection_.screen && selection_.kind == (slice ? QLatin1String("slice") : QLatin1String("mask")) && i == selection_.index) current = row;
      }
    }
  }
  tree_->expandAll();
  if (current) tree_->setCurrentItem(current);
  rebuilding_ = false;
}

void OutputEditor::rebuildProperties() {
  // A new page each time: the old one may hold the widget whose signal is running.
  if (page_) { page_->hide(); page_->deleteLater(); }
  page_ = new QWidget(properties_);
  form_ = new QFormLayout(page_);
  static_cast<QVBoxLayout*>(properties_->layout())->addWidget(page_, 0, Qt::AlignTop);
  page_->show();
  Value* screen = screenValue(selection_.screen);
  if (!screen) return;
  const auto edit = [this](std::function<void()> apply, bool structure = false) { checkpoint(); apply(); changed(structure); };
  const auto lineEdit = [&](const QString& label, Value* owner, const std::string& key, int max) {
    auto* field = new QLineEdit(str(owner->find(key)), page_);
    field->setMaxLength(max);
    connect(field, &QLineEdit::editingFinished, this, [this, field, key, edit] {
      Value* target = selection_.kind == QLatin1String("screen") ? screenValue(selection_.screen) : selectedItem();
      if (target && str(target->find(key)) != field->text()) edit([target, field, key] { set(target, key, field->text().toStdString()); }, true);
    });
    form_->addRow(label, field);
  };
  const auto checkBox = [&](const QString& label, Value* owner, const std::string& key) {
    auto* box = new QCheckBox(label, page_);
    box->setChecked(flag(owner->find(key)));
    connect(box, &QCheckBox::toggled, this, [this, key, edit](bool on) {
      Value* target = selection_.kind == QLatin1String("screen") ? screenValue(selection_.screen) : selectedItem();
      if (target) edit([target, key, on] { set(target, key, on); }, true);
    });
    form_->addRow(QString(), box);
  };
  const auto numberField = [&](const QString& label, double value, double min, double max, int decimals, std::function<void(double)> apply) {
    auto* box = new QDoubleSpinBox(page_);
    box->setRange(min, max);
    box->setDecimals(decimals);
    box->setValue(value);
    box->setKeyboardTracking(false);
    connect(box, &QDoubleSpinBox::valueChanged, this, [edit, apply](double v) { edit([apply, v] { apply(v); }); });
    form_->addRow(label, box);
    return box;
  };

  const std::tuple<QString, const char*, double> colours[] = {{tr("Opacity"), "opacity", 0}, {tr("Brightness"), "brightness", -1}, {tr("Contrast"), "contrast", -1},
                                                              {tr("Red"), "red", -1}, {tr("Green"), "green", -1}, {tr("Blue"), "blue", -1}};

  if (!others_.empty()) { groupProperties(); return; }
  // A mask's outline: how its points join, and preset shapes.
  const auto outlineFields = [&](bool ownMask) {
    const auto target = [this, ownMask] { return ownMask ? member(selectedItem(), "mask") : selectedItem(); };
    auto* mode = new QComboBox(page_);
    mode->setObjectName(QStringLiteral("pointMode"));
    mode->addItem(tr("Straight"), QStringLiteral("linear"));
    mode->addItem(tr("Curved (bezier)"), QStringLiteral("bezier"));
    mode->setCurrentIndex(std::max(0, mode->findData(str(target()->find("mode")))));
    connect(mode, &QComboBox::activated, this, [mode, target, edit] {
      edit([mode, target] {
        Value* mask = target();
        set(mask, "mode", mode->currentData().toString().toStdString());
        // Straight outlines have no handles.
        if (mode->currentIndex() == 0)
          for (int i = 0; i < count(mask->find("points")); ++i)
            for (const char* key : {"in", "out"}) json::mutableObject(*element(member(mask, "points"), i))->erase(key);
      }, true);
    });
    form_->addRow(tr("Points"), mode);
    auto* shapes = new QHBoxLayout;
    for (auto [label, shape] : {std::pair{tr("Rectangle"), "rect"}, {tr("Ellipse"), "ellipse"}, {tr("Triangle"), "triangle"}}) {
      auto* b = new QPushButton(label, page_);
      b->setAutoDefault(false);
      const std::string name = shape;
      connect(b, &QPushButton::clicked, this, [this, name] { applyShape(name); });
      shapes->addWidget(b);
    }
    form_->addRow(shapes);
  };

  if (selection_.kind == QLatin1String("screen")) {
    form_->addRow(new QLabel(tr("<b>Screen</b>"), page_));
    lineEdit(tr("Name"), screen, "name", 128);
    checkBox(tr("Enabled"), screen, "enabled");
    Value* device = member(screen, "device");
    auto* type = new QComboBox(page_);
    type->addItem(tr("Virtual"), QStringLiteral("virtual"));
    type->addItem(QStringLiteral("Spout"), QStringLiteral("spout"));
    type->addItem(QStringLiteral("NDI®"), QStringLiteral("ndi"));
    for (const Value& display : context_.displays)
      type->addItem(tr("Display: %1").arg(str(display.find("label"))), QStringLiteral("display:") + (display.find("id")->isString() ? str(display.find("id")) : QString::number(num(display.find("id")))));
    const QString current = str(device->find("type")) == QLatin1String("display") ? QStringLiteral("display:") + str(device->find("displayId")) : str(device->find("type"));
    type->setCurrentIndex(std::max(0, type->findData(current)));
    connect(type, &QComboBox::activated, this, [this, type, edit] {
      const QString value = type->currentData().toString();
      edit([this, value] {
        Value* screen = screenValue(selection_.screen);
        Value* device = member(screen, "device");
        const double oldW = num(device->find("width")), oldH = num(device->find("height"));
        double w = oldW, h = oldH;
        if (value.startsWith(QLatin1String("display:"))) {
          const QString id = value.mid(8);
          for (const Value& display : context_.displays)
            if ((display.find("id")->isString() ? str(display.find("id")) : QString::number(num(display.find("id")))) == id) {
              w = std::clamp(std::round(num(display.find("width"), oldW)), 1.0, double(kMaxDimension));
              h = std::clamp(std::round(num(display.find("height"), oldH)), 1.0, double(kMaxDimension));
            }
          // Each physical output drives one screen: another screen on it becomes virtual.
          for (int s = 0; s < count(config_.find("screens")); ++s) {
            Value* other = screenValue(s);
            Value* otherDevice = member(other, "device");
            if (other != screen && str(otherDevice->find("type")) == QLatin1String("display") && str(otherDevice->find("displayId")) == id)
              set(other, "device", Object{{"type", "virtual"}, {"width", *otherDevice->find("width")}, {"height", *otherDevice->find("height")}});
          }
          set(screen, "device", Object{{"type", "display"}, {"displayId", id.toStdString()}, {"width", w}, {"height", h}});
        } else if (value == QLatin1String("spout") || value == QLatin1String("ndi")) {
          const QString name = str(device->find("name")).isEmpty() ? str(screen->find("name")) : str(device->find("name"));
          set(screen, "device", Object{{"type", value.toStdString()}, {"name", name.toStdString()}, {"width", w}, {"height", h}});
        } else {
          set(screen, "device", Object{{"type", "virtual"}, {"width", w}, {"height", h}});
        }
        // rescaleScreen(): the mapping keeps its proportions.
        const double fx = w / oldW, fy = h / oldH;
        if (fx != 1 || fy != 1) {
          const auto scale = [&](Value* list) { for (int i = 0; i < count(list); ++i) { Value* p = element(list, i); setPoint(p, num(p->find("x")) * fx, num(p->find("y")) * fy); } };
          for (int i = 0; i < count(screen->find("slices")); ++i) {
            Value* out = member(element(member(screen, "slices"), i), "output");
            scale(member(out, "corners"));
            scale(member(out, "points"));
          }
          for (int i = 0; i < count(screen->find("masks")); ++i) scale(member(element(member(screen, "masks"), i), "points"));
        }
      }, true);
    });
    form_->addRow(tr("Device"), type);
    if (str(device->find("type")) == QLatin1String("spout") || str(device->find("type")) == QLatin1String("ndi")) lineEdit(tr("Sender name"), device, "name", 128);
    const auto resize = [this](bool width, double value) {
      Value* screen = screenValue(selection_.screen);
      Value* device = member(screen, "device");
      const double oldW = num(device->find("width")), oldH = num(device->find("height"));
      const double w = width ? std::round(value) : oldW, h = width ? oldH : std::round(value);
      set(device, "width", w);
      set(device, "height", h);
      const double fx = w / oldW, fy = h / oldH;
      const auto scale = [&](Value* list) { for (int i = 0; i < count(list); ++i) { Value* p = element(list, i); setPoint(p, num(p->find("x")) * fx, num(p->find("y")) * fy); } };
      for (int i = 0; i < count(screen->find("slices")); ++i) {
        Value* out = member(element(member(screen, "slices"), i), "output");
        scale(member(out, "corners"));
        scale(member(out, "points"));
      }
      for (int i = 0; i < count(screen->find("masks")); ++i) scale(member(element(member(screen, "masks"), i), "points"));
    };
    if (str(device->find("type")) != QLatin1String("display")) {
      numberField(tr("Width"), num(device->find("width")), 1, kMaxDimension, 0, [resize](double v) { resize(true, v); });
      numberField(tr("Height"), num(device->find("height")), 1, kMaxDimension, 0, [resize](double v) { resize(false, v); });
    }
    const auto screenField = [&](const QString& label, const std::string& key, double min, double max, int decimals) {
      return numberField(label, num(screen->find(key)), min, max, decimals, [this, key](double v) { set(screenValue(selection_.screen), key, v); });
    };
    screenField(tr("Delay (ms)"), "delay", 0, 100, 0)->setToolTip(tr("Shows this screen later, to match slower displays"));
    screenField(tr("Black level"), "blackLevel", 0, 1, 2);
    for (const auto& [label, key, min] : colours) screenField(label, key, min, 1, 2);
    return;
  }

  Value* item = selectedItem();
  if (selection_.kind == QLatin1String("mask")) {
    form_->addRow(new QLabel(tr("<b>Mask</b>"), page_));
    lineEdit(tr("Name"), item, "name", 128);
    checkBox(tr("Enabled"), item, "enabled");
    checkBox(tr("Invert"), item, "invert");
    outlineFields(false);
    return;
  }
  form_->addRow(new QLabel(tr("<b>Slice</b>"), page_));
  lineEdit(tr("Name"), item, "name", 128);
  checkBox(tr("Enabled"), item, "enabled");
  checkBox(tr("Solo"), item, "solo");
  checkBox(tr("Bypass"), item, "bypass");
  Value* input = member(item, "input");
  auto* source = new QComboBox(page_);
  source->addItem(tr("Composition"), QStringLiteral("composition"));
  for (const auto& [id, name] : context_.sources) source->addItem(name, QString::fromStdString(id));
  // What a virtual screen maps can be mapped again.
  for (int s = 0; s < count(config_.find("screens")); ++s) {
    const Value* other = screenValue(s);
    if (s != selection_.screen && str(other->find("device")->find("type")) == QLatin1String("virtual")) source->addItem(tr("Virtual: %1").arg(str(other->find("name"))), QStringLiteral("screen:") + str(other->find("id")));
  }
  source->setObjectName(QStringLiteral("sliceSource"));
  source->setCurrentIndex(std::max(0, source->findData(str(input->find("source")))));
  connect(source, &QComboBox::activated, this, [this, source, edit] {
    edit([this, source] { set(member(selectedItem(), "input"), "source", source->currentData().toString().toStdString()); });
  });
  form_->addRow(tr("Source"), source);
  const bool polygon = str(item->find("type")) == QLatin1String("polygon");
  if (!polygon) {
    const Value* rect = input->find("rect");
    const double cw = context_.compositionWidth, ch = context_.compositionHeight;
    for (auto [label, key, max] : {std::tuple{tr("Input X"), "x", cw}, {tr("Input Y"), "y", ch}, {tr("Input width"), "width", cw}, {tr("Input height"), "height", ch}}) {
      const std::string field = key;
      numberField(label, num(rect->find(key)), field == "x" || field == "y" ? -max : 1, max * 4, 1, [this, field](double v) { set(member(member(selectedItem(), "input"), "rect"), field, v); });
    }
    numberField(tr("Rotation"), num(input->find("rotation")), -36000, 36000, 1, [this](double v) { set(member(selectedItem(), "input"), "rotation", v); });
  }
  for (auto [label, key] : {std::pair{tr("Flip horizontally"), "flipH"}, {tr("Flip vertically"), "flipV"}}) {
    auto* box = new QCheckBox(label, page_);
    box->setChecked(flag(input->find(key)));
    const std::string field = key;
    connect(box, &QCheckBox::toggled, this, [this, field, edit](bool on) { edit([this, field, on] { set(member(selectedItem(), "input"), field, on); }); });
    form_->addRow(QString(), box);
  }
  // The slice's own mask, on the Input Selection stage.
  const Value* mask = item->find("mask");
  for (auto [label, key] : {std::pair{tr("Slice mask"), "enabled"}, {tr("Invert slice mask"), "invert"}}) {
    auto* box = new QCheckBox(label, page_);
    box->setChecked(flag(mask->find(key)));
    const std::string field = key;
    connect(box, &QCheckBox::toggled, this, [this, field, edit](bool on) {
      // A mask that has no outline yet starts as a rectangle (without one it cannot be on).
      if (field == "enabled" && on && count(selectedItem()->find("mask")->find("points")) < 3) { applyShape("rect"); return; }
      edit([this, field, on] { set(member(selectedItem(), "mask"), field, on); }, true);
    });
    form_->addRow(QString(), box);
  }
  if (flag(mask->find("enabled"))) outlineFields(true);
  if (!polygon) {
    Value* warp = member(member(item, "output"), "warp");
    auto* mode = new QComboBox(page_);
    for (auto [value, label] : {std::pair{"none", tr("Corner pin")}, {"perspective", tr("Perspective")}, {"grid", tr("Grid warp")}, {"bezier", tr("Bezier warp")}}) mode->addItem(label, QString::fromLatin1(value));
    mode->setCurrentIndex(std::max(0, mode->findData(str(warp->find("mode")))));
    connect(mode, &QComboBox::activated, this, [this, mode, edit] {
      edit([this, mode] {
        Value* warp = member(member(selectedItem(), "output"), "warp");
        set(warp, "mode", mode->currentData().toString().toStdString());
        // Only bezier grids have tangents.
        if (mode->currentData().toString() != QLatin1String("bezier"))
          for (int i = 0; i < count(warp->find("points")); ++i)
            for (const char* key : {"hu", "hv"}) json::mutableObject(*element(member(warp, "points"), i))->erase(key);
      }, true);
    });
    form_->addRow(tr("Warp"), mode);
    if (str(warp->find("mode")) == QLatin1String("grid") || str(warp->find("mode")) == QLatin1String("bezier")) {
      // resizeWarp(): the current warp is re-sampled onto the new grid.
      const auto resizeWarp = [this](bool cols, double value) {
        Value* warpValue = member(member(selectedItem(), "output"), "warp");
        const auto parsed = output::fromjson::warp(warpValue);
        const output::WarpEvaluator evaluate = output::createWarpEvaluator(parsed ? &*parsed : nullptr);
        const int c = cols ? static_cast<int>(value) : static_cast<int>(num(warpValue->find("cols"), 2));
        const int r = cols ? static_cast<int>(num(warpValue->find("rows"), 2)) : static_cast<int>(value);
        Array grid;
        for (int j = 0; j < r; ++j)
          for (int i = 0; i < c; ++i) {
            const output::Point p = evaluate(static_cast<double>(i) / (c - 1), static_cast<double>(j) / (r - 1));
            grid.push_back(Object{{"x", p.x}, {"y", p.y}});
          }
        set(member(member(selectedItem(), "output"), "warp"), "points", grid);
        set(member(member(selectedItem(), "output"), "warp"), "cols", c);
        set(member(member(selectedItem(), "output"), "warp"), "rows", r);
      };
      numberField(tr("Columns"), num(warp->find("cols"), 2), 2, kMaxWarp, 0, [resizeWarp](double v) { resizeWarp(true, v); });
      numberField(tr("Rows"), num(warp->find("rows"), 2), 2, kMaxWarp, 0, [resizeWarp](double v) { resizeWarp(false, v); });
      auto* reset = new QPushButton(tr("Reset warp"), page_);
      reset->setAutoDefault(false);
      connect(reset, &QPushButton::clicked, this, [this, edit] {
        edit([this] {
          Value* warp = member(member(selectedItem(), "output"), "warp");
          set(warp, "points", fresh(output::identityWarpPoints(static_cast<int>(num(warp->find("cols"), 2)), static_cast<int>(num(warp->find("rows"), 2)))));
        });
      });
      form_->addRow(QString(), reset);
    }
  }
  auto* blend = new QComboBox(page_);
  blend->addItem(tr("Normal"), QStringLiteral("normal"));
  blend->addItem(tr("Add"), QStringLiteral("add"));
  blend->setCurrentIndex(std::max(0, blend->findData(str(item->find("blendMode")))));
  connect(blend, &QComboBox::activated, this, [this, blend, edit] { edit([this, blend] { set(selectedItem(), "blendMode", blend->currentData().toString().toStdString()); }); });
  form_->addRow(tr("Blend"), blend);
  const Value* soft = item->find("softEdge");
  for (auto [label, key] : {std::pair{tr("Soft edge left"), "left"}, {tr("Soft edge right"), "right"}, {tr("Soft edge top"), "top"}, {tr("Soft edge bottom"), "bottom"}}) {
    const std::string field = key;
    numberField(label, num(soft->find(key)), 0, 1, 2, [this, field](double v) { set(member(selectedItem(), "softEdge"), field, v); });
  }
  for (auto [label, key, min, max] : {std::tuple{tr("Edge gamma"), "gamma", 0.1, 4.0}, {tr("Edge power"), "power", 0.1, 8.0}, {tr("Edge luminance"), "luminance", 0.0, 1.0}}) {
    const std::string field = key;
    numberField(label, num(soft->find(key)), min, max, 2, [this, field](double v) { set(member(selectedItem(), "softEdge"), field, v); });
  }
  for (const auto& [label, key, min] : colours) {
    const std::string field = key;
    numberField(label, num(item->find(key)), min, 1, 2, [this, field](double v) { set(selectedItem(), field, v); });
  }
  checkBox(tr("Key output"), item, "isKey");
  checkBox(tr("Black background"), item, "blackBg");
  auto* matchRow = new QHBoxLayout;
  auto* toOutput = new QPushButton(tr("Output = input"), page_);
  toOutput->setToolTip(tr("Match the output shape to the input selection"));
  auto* toInput = new QPushButton(tr("Input = output"), page_);
  toOutput->setAutoDefault(false);
  toInput->setAutoDefault(false);
  toInput->setToolTip(tr("Match the input selection to the output shape"));
  connect(toOutput, &QPushButton::clicked, this, [this] { matchSelection(true); });
  connect(toInput, &QPushButton::clicked, this, [this] { matchSelection(false); });
  matchRow->addWidget(toOutput);
  matchRow->addWidget(toInput);
  form_->addRow(matchRow);
}

// Several items: their shared frame on this tab, and settings for all of them.
void OutputEditor::groupProperties() {
  form_->addRow(new QLabel(tr("<b>%1 selected</b>").arg(selectedItems().size()), page_));
  if (const auto frame = stage_->selectionFrame()) {
    auto* box = new QDoubleSpinBox(page_);
    box->setObjectName(QStringLiteral("groupRotation"));
    box->setRange(-36000, 36000);
    box->setDecimals(1);
    box->setValue(frame->rot * 180 / 3.14159265358979323846);
    box->setKeyboardTracking(false);
    connect(box, &QDoubleSpinBox::valueChanged, this, [this](double v) { stage_->rotateSelection(v); });
    form_->addRow(tr("Rotation"), box);
  }
  auto* enabled = new QCheckBox(tr("Enabled"), page_);
  enabled->setChecked(flag(selectedItem()->find("enabled")));
  connect(enabled, &QCheckBox::toggled, this, [this](bool on) {
    checkpoint();
    for (const OutputItem& item : selectedItems()) set(itemValue(item), "enabled", on);
    changed(true);
  });
  form_->addRow(QString(), enabled);
  if (!selectedItem()->find("opacity")) return;
  auto* opacity = new QDoubleSpinBox(page_);
  opacity->setRange(0, 1);
  opacity->setSingleStep(0.05);
  opacity->setValue(num(selectedItem()->find("opacity"), 1));
  opacity->setKeyboardTracking(false);
  connect(opacity, &QDoubleSpinBox::valueChanged, this, [this](double v) {
    checkpoint();
    for (const OutputItem& item : selectedItems()) if (item.kind == QLatin1String("slice")) set(itemValue(item), "opacity", v);
    changed(false);
  });
  form_->addRow(tr("Opacity"), opacity);
}

void OutputEditor::applyShape(const std::string& shape) {
  Value* item = selectedItem();
  if (!item) return;
  checkpoint();
  const bool own = selection_.kind == QLatin1String("slice");
  output::Rect b;
  if (own) {
    b = output::polygonBounds(output::sliceInputOutline(output::fromjson::slice(*item)));
    b = {b.x + b.width * 0.1, b.y + b.height * 0.1, b.width * 0.8, b.height * 0.8};
  } else b = output::polygonBounds(points(item->find("points")));
  Value* mask = own ? member(item, "mask") : item;
  set(mask, "points", fresh(output::shapePoints(shape, Object{{"x", b.x}, {"y", b.y}, {"width", b.width}, {"height", b.height}})));
  set(mask, "mode", shape == "ellipse" ? "bezier" : "linear");
  if (own) {
    set(mask, "enabled", true);
    setTab(QStringLiteral("input"));
    setMode(QStringLiteral("points"));
  }
  changed(true);
}

}  // namespace prism::ui
