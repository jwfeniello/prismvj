#include "converter_panel.h"

#include <QCheckBox>
#include <QComboBox>
#include <QCoreApplication>
#include <QDir>
#include <QDoubleSpinBox>
#include <QDragEnterEvent>
#include <QDropEvent>
#include <QFileDialog>
#include <QFileInfo>
#include <QFormLayout>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QLabel>
#include <QMimeData>
#include <QPushButton>
#include <QSignalBlocker>
#include <QSlider>
#include <QSpinBox>
#include <QStandardPaths>
#include <QThread>
#include <QTreeWidget>
#include <QUrl>
#include <QUuid>
#include <QVBoxLayout>

#include <algorithm>
#include <cmath>

#include "animation_strip.h"
#include "logic/hap_convert.h"

namespace prism::ui {

namespace hap = prism::logic::hap;
using json::Object;
using json::Value;

namespace {
constexpr int kConcurrency = 2;
constexpr int kMaxFiles = 500;
const QStringList kMovies{QStringLiteral("mov"), QStringLiteral("mp4"), QStringLiteral("m4v"), QStringLiteral("avi"), QStringLiteral("mkv"), QStringLiteral("webm"), QStringLiteral("mxf"),
                          QStringLiteral("mpg"), QStringLiteral("mpeg"), QStringLiteral("wmv"), QStringLiteral("flv"), QStringLiteral("ts"), QStringLiteral("mts"), QStringLiteral("m2ts"),
                          QStringLiteral("gif"), QStringLiteral("ogv"), QStringLiteral("dv"), QStringLiteral("3gp"), QStringLiteral("y4m")};
const QStringList kStills{QStringLiteral("png"), QStringLiteral("jpg"), QStringLiteral("jpeg"), QStringLiteral("tif"), QStringLiteral("tiff"), QStringLiteral("tga"), QStringLiteral("bmp"), QStringLiteral("webp"), QStringLiteral("exr")};
QString clock(double seconds) {
  const int whole = static_cast<int>(seconds);
  return QStringLiteral("%1:%2.%3").arg(whole / 60).arg(whole % 60, 2, 10, QLatin1Char('0')).arg(static_cast<int>((seconds - whole) * 100), 2, 10, QLatin1Char('0'));
}
// FFmpeg's name for the frames: "shot.%04d.png".
std::string framePattern(const media::ImageSequence& sequence) {
  const auto escaped = [](const std::string& text) { std::string out; for (const char c : text) { out += c; if (c == '%') out += c; } return out; };
  return escaped(sequence.directory) + "/" + escaped(sequence.prefix) + (sequence.padding > 1 ? "%0" + std::to_string(sequence.padding) + "d" : "%d") + escaped(sequence.suffix);
}
double num(const Value& value, std::string_view key) {
  const Value* found = value.isObject() ? value.find(key) : nullptr;
  return found && found->isNumber() ? found->asNumber() : 0;
}
std::string str(const Value& value, std::string_view key) {
  const Value* found = value.isObject() ? value.find(key) : nullptr;
  return found && found->isString() ? found->asString() : "";
}
QStringList qargs(const std::vector<std::string>& args) {
  QStringList out;
  for (const std::string& arg : args) out << QString::fromStdString(arg);
  return out;
}
}  // namespace

// discoverExecutable() of reference/node/media-converter.cjs: PRISM_<NAME>_PATH,
// ffprobe beside PRISM_FFMPEG_PATH, the app's tools folder, C:\ffmpeg\bin, PATH.
QString ConverterPanel::findTool(const QString& name) {
  const QString file = name + QStringLiteral(".exe");
  const QString explicitPath = qEnvironmentVariable(("PRISM_" + name.toUpper() + "_PATH").toLatin1().constData());
  if (!explicitPath.isEmpty()) return QFileInfo(explicitPath).isFile() ? QFileInfo(explicitPath).absoluteFilePath() : QString();
  QStringList candidates;
  if (name == QLatin1String("ffprobe") && !qEnvironmentVariable("PRISM_FFMPEG_PATH").isEmpty()) candidates << QFileInfo(qEnvironmentVariable("PRISM_FFMPEG_PATH")).dir().filePath(file);
  const QDir app(QCoreApplication::applicationDirPath());
  candidates << app.filePath(QStringLiteral("tools/") + file) << app.filePath(QStringLiteral("tools/%1/bin/%2").arg(name, file)) << QStringLiteral("C:/ffmpeg/bin/") + file;
  for (const QString& candidate : candidates)
    if (QFileInfo(candidate).isFile()) return QFileInfo(candidate).absoluteFilePath();
  return QStandardPaths::findExecutable(name);
}

ConverterPanel::ConverterPanel(QWidget* parent) : QWidget(parent), ffmpeg_(findTool(QStringLiteral("ffmpeg"))), ffprobe_(findTool(QStringLiteral("ffprobe"))) {
  auto* layout = new QVBoxLayout(this);
  tools_ = new QLabel(this);
  tools_->setWordWrap(true);
  tools_->setText(ffmpeg_.isEmpty() || ffprobe_.isEmpty() ? tr("ffmpeg and ffprobe were not found. Install FFmpeg (on PATH or in C:\\ffmpeg\\bin), put it in PrismVJ's tools folder, or set PRISM_FFMPEG_PATH.") : QString());
  tools_->setVisible(!tools_->text().isEmpty());
  layout->addWidget(tools_);
  list_ = new QTreeWidget(this);
  list_->setHeaderLabels({tr("File"), tr("Codec"), tr("Size"), tr("Status")});
  list_->setRootIsDecorated(false);
  setAcceptDrops(true);
  connect(list_, &QTreeWidget::currentItemChanged, this, [this] { showSelected(); });
  list_->header()->setSectionResizeMode(0, QHeaderView::Stretch);
  layout->addWidget(list_, 1);
  previewBox_ = new QWidget(this);
  auto* previewLayout = new QVBoxLayout(previewBox_);
  previewLayout->setContentsMargins(0, 0, 0, 0);
  picture_ = new QLabel(previewBox_);
  picture_->setAlignment(Qt::AlignCenter);
  picture_->setMinimumHeight(140);
  previewLayout->addWidget(picture_);
  position_ = new QSlider(Qt::Horizontal, previewBox_);
  position_->setObjectName(QStringLiteral("converterPosition"));
  position_->setRange(0, 1000);
  previewLayout->addWidget(position_);
  range_ = new InOutBar(previewBox_);
  range_->setToolTip(tr("Drag the ends to convert only a part"));
  previewLayout->addWidget(range_);
  times_ = new QLabel(previewBox_);
  times_->setObjectName(QStringLiteral("converterTimes"));
  previewLayout->addWidget(times_);
  layout->addWidget(previewBox_);
  previewBox_->hide();
  connect(position_, &QSlider::valueChanged, this, [this](int value) { if (const int i = selected(); i >= 0) preview(static_cast<std::size_t>(i), value / 1000.0 * num(items_[static_cast<std::size_t>(i)].info, "duration")); });
  connect(range_, &InOutBar::changed, this, [this](double lo, double hi) {
    const int i = selected();
    if (i < 0) return;
    const double duration = num(items_[static_cast<std::size_t>(i)].info, "duration"), before = items_[static_cast<std::size_t>(i)].trimStart;
    setTrim(static_cast<std::size_t>(i), lo * duration, hi >= 1 ? 0 : hi * duration);
    // The picture shows the end being dragged.
    preview(static_cast<std::size_t>(i), std::abs(lo * duration - before) > 1e-9 ? lo * duration : hi * duration);
  });
  auto* form = new QFormLayout;
  format_ = new QComboBox(this);
  for (auto [label, value] : {std::pair{tr("Automatic (HAP, or HAP Alpha when transparent)"), "auto"}, {tr("Automatic, high quality (HAP Q or HAP Alpha)"), "auto_q"},
                              {tr("HAP"), "hap"}, {tr("HAP Alpha"), "hap_alpha"}, {tr("HAP Q"), "hap_q"}})
    format_->addItem(label, QString::fromLatin1(value));
  form->addRow(tr("Format"), format_);
  size_ = new QComboBox(this);
  size_->addItem(tr("Source size"), QStringLiteral("source"));
  size_->addItem(tr("Custom"), QStringLiteral("custom"));
  width_ = new QSpinBox(this);
  height_ = new QSpinBox(this);
  for (QSpinBox* box : {width_, height_}) { box->setRange(4, 8192); box->setSingleStep(4); }
  width_->setValue(1920);
  height_->setValue(1080);
  auto* sizeRow = new QHBoxLayout;
  sizeRow->addWidget(size_);
  sizeRow->addWidget(width_);
  sizeRow->addWidget(new QLabel(QStringLiteral("×"), this));
  sizeRow->addWidget(height_);
  form->addRow(tr("Size"), sizeRow);
  const auto custom = [this] { const bool on = size_->currentData().toString() == QLatin1String("custom"); width_->setEnabled(on); height_->setEnabled(on); scaling_->setEnabled(on); };
  scaling_ = new QComboBox(this);
  scaling_->addItem(tr("Fit (letterbox)"), QStringLiteral("fit"));
  scaling_->addItem(tr("Fill (crop)"), QStringLiteral("fill"));
  scaling_->addItem(tr("Stretch"), QStringLiteral("stretch"));
  form->addRow(tr("Scaling"), scaling_);
  connect(size_, &QComboBox::currentIndexChanged, this, custom);
  custom();
  fps_ = new QComboBox(this);
  fps_->addItem(tr("Source rate"), 0.0);
  for (double rate : {23.976, 24.0, 25.0, 29.97, 30.0, 50.0, 59.94, 60.0}) fps_->addItem(QString::number(rate), rate);
  form->addRow(tr("Frame rate"), fps_);
  auto* audioRow = new QHBoxLayout;
  audio_ = new QCheckBox(tr("Keep"), this);
  audio_->setChecked(true);
  sampleRate_ = new QComboBox(this);
  sampleRate_->addItem(tr("Source rate"), 0);
  for (int rate : {44100, 48000, 96000}) sampleRate_->addItem(tr("%1 kHz").arg(rate / 1000.0), rate);
  bitDepth_ = new QComboBox(this);
  for (int bits : {16, 24}) bitDepth_->addItem(tr("%1 bit").arg(bits), bits);
  connect(audio_, &QCheckBox::toggled, sampleRate_, &QWidget::setEnabled);
  connect(audio_, &QCheckBox::toggled, bitDepth_, &QWidget::setEnabled);
  audioRow->addWidget(audio_);
  audioRow->addWidget(sampleRate_, 1);
  audioRow->addWidget(bitDepth_, 1);
  form->addRow(tr("Sound"), audioRow);
  sequenceFps_ = new QDoubleSpinBox(this);
  sequenceFps_->setObjectName(QStringLiteral("sequenceFps"));
  sequenceFps_->setRange(1, 240);
  sequenceFps_->setValue(25);
  sequenceFps_->setSuffix(tr(" fps"));
  sequenceFps_->setToolTip(tr("How fast image sequences play"));
  connect(sequenceFps_, &QDoubleSpinBox::valueChanged, this, [this] {
    for (std::size_t i = 0; i < items_.size(); ++i)
      if (items_[i].sequence && !items_[i].info.isNull() && items_[i].status != Status::Queued && items_[i].status != Status::Running) { timeSequence(items_[i]); refresh(i); }
    showSelected();
  });
  form->addRow(tr("Image sequences"), sequenceFps_);
  output_ = new QComboBox(this);
  output_->addItem(tr("Beside the source"), QStringLiteral("beside"));
  output_->addItem(tr("In a subfolder"), QStringLiteral("subfolder"));
  output_->addItem(tr("In a folder…"), QStringLiteral("folder"));
  connect(output_, &QComboBox::activated, this, [this] { if (output_->currentData().toString() == QLatin1String("folder")) chooseFolder(); });
  form->addRow(tr("Output"), output_);
  layout->addLayout(form);
  auto* buttons = new QHBoxLayout;
  auto* add = new QPushButton(tr("Add files…"), this);
  connect(add, &QPushButton::clicked, this, [this] {
    const QStringList paths = QFileDialog::getOpenFileNames(this, tr("Add movies or image sequences to convert"), QString(), tr("Movies and images (%1);;All files (*)").arg(QStringLiteral("*.") + (kMovies + kStills).join(QStringLiteral(" *."))));
    addFiles(paths);
  });
  auto* folder = new QPushButton(tr("Add folder…"), this);
  connect(folder, &QPushButton::clicked, this, [this] {
    const QString path = QFileDialog::getExistingDirectory(this, tr("Add a folder of movies or image sequences"));
    if (!path.isEmpty()) addFiles({path});
  });
  convert_ = new QPushButton(tr("Convert"), this);
  connect(convert_, &QPushButton::clicked, this, &ConverterPanel::convert);
  cancel_ = new QPushButton(tr("Cancel"), this);
  connect(cancel_, &QPushButton::clicked, this, &ConverterPanel::cancel);
  buttons->addWidget(add);
  buttons->addWidget(folder);
  buttons->addStretch(1);
  buttons->addWidget(convert_);
  buttons->addWidget(cancel_);
  layout->addLayout(buttons);
}

ConverterPanel::~ConverterPanel() {
  for (Item& item : items_)
    if (item.process) { item.process->disconnect(this); item.process->kill(); item.process->waitForFinished(2000); }
  if (previewProcess_) { previewProcess_->disconnect(this); previewProcess_->kill(); previewProcess_->waitForFinished(2000); }
}

Value ConverterPanel::settings() const {
  Object size{{"mode", size_->currentData().toString().toStdString()}, {"width", width_->value()}, {"height", height_->value()}};
  return Object{{"format", format_->currentData().toString().toStdString()}, {"size", size}, {"scaling", scaling_->currentData().toString().toStdString()},
                {"audio", Object{{"enabled", audio_->isChecked()}, {"sampleRate", sampleRate_->currentData().toInt()}, {"bitDepth", bitDepth_->currentData().toInt()}}},
                {"fps", fps_->currentData().toDouble()}, {"output", Object{{"mode", output_->currentData().toString().toStdString()}, {"folder", folder_.toStdString()}}}};
}

void ConverterPanel::setSettings(const Value& raw) {
  const Value normal = hap::normalizeSettings(raw);
  const auto select = [](QComboBox* box, const QVariant& value) { const int at = box->findData(value); if (at >= 0) box->setCurrentIndex(at); };
  select(format_, QString::fromStdString(str(normal, "format")));
  const Value& size = *normal.find("size");
  select(size_, QString::fromStdString(str(size, "mode")));
  if (str(size, "mode") == "custom") { width_->setValue(static_cast<int>(num(size, "width"))); height_->setValue(static_cast<int>(num(size, "height"))); }
  select(scaling_, QString::fromStdString(str(normal, "scaling")));
  select(fps_, num(normal, "fps"));
  const Value& audio = *normal.find("audio");
  audio_->setChecked(audio.find("enabled")->asBool());
  select(sampleRate_, static_cast<int>(num(audio, "sampleRate")));
  select(bitDepth_, static_cast<int>(num(audio, "bitDepth")));
  const Value& output = *normal.find("output");
  folder_ = QString::fromStdString(str(output, "folder"));
  select(output_, QString::fromStdString(str(output, "mode")));
}

void ConverterPanel::chooseFolder() {
  const QString folder = QFileDialog::getExistingDirectory(this, tr("Write HAP files to"), folder_);
  if (!folder.isEmpty()) folder_ = folder;
  else if (folder_.isEmpty()) output_->setCurrentIndex(0);
}

bool ConverterPanel::busy() const {
  return std::any_of(items_.begin(), items_.end(), [](const Item& item) { return item.status == Status::Probing || item.status == Status::Queued || item.status == Status::Running; });
}

void ConverterPanel::addFiles(const QStringList& paths) {
  for (const QString& path : paths) {
    const QFileInfo info(path);
    if (info.isDir()) { addFolder(info.absoluteFilePath(), 0); continue; }
    if (kStills.contains(info.suffix().toLower())) {
      if (auto sequence = media::findImageSequence(info.absoluteFilePath().toStdString())) {
        const QString first = QString::fromStdString(sequence->framePath(0));  // before it is moved
        add(first, std::move(sequence));
        continue;
      }
      emit message(tr("%1 is not part of a numbered image sequence.").arg(info.fileName()));
      continue;
    }
    add(info.absoluteFilePath(), std::nullopt);
  }
}

// sourcesFor(): the longest image sequence of each folder, then its movies.
void ConverterPanel::addFolder(const QString& folder, int depth) {
  const QDir directory(folder);
  std::optional<media::ImageSequence> best;
  std::uint64_t covered = 0;
  for (const QFileInfo& file : directory.entryInfoList(QDir::Files, QDir::Name)) {
    if (!kStills.contains(file.suffix().toLower())) continue;
    if (covered) { --covered; continue; }  // a frame of the sequence just found
    auto sequence = media::findImageSequence(file.absoluteFilePath().toStdString());
    if (!sequence) continue;
    covered = sequence->count - 1;
    if (!best || sequence->count > best->count) best = std::move(sequence);
  }
  if (best) { const QString first = QString::fromStdString(best->framePath(0)); add(first, std::move(best)); }
  if (depth > 2) return;
  for (const QFileInfo& entry : directory.entryInfoList(QDir::Files | QDir::Dirs | QDir::NoDotAndDotDot | QDir::NoSymLinks, QDir::Name | QDir::LocaleAware)) {
    if (items_.size() >= kMaxFiles) return;
    if (entry.isDir()) addFolder(entry.absoluteFilePath(), depth + 1);
    else if (kMovies.contains(entry.suffix().toLower())) add(entry.absoluteFilePath(), std::nullopt);
  }
}

void ConverterPanel::add(const QString& path, std::optional<media::ImageSequence> sequence) {
  if (std::any_of(items_.begin(), items_.end(), [&](const Item& item) { return QFileInfo(item.path) == QFileInfo(path) && item.status != Status::Done; })) return;
  Item item;
  item.path = QFileInfo(path).absoluteFilePath();
  item.sequence = std::move(sequence);
  item.row = new QTreeWidgetItem(list_, {item.sequence ? tr("%1 (%2 images)").arg(QFileInfo(path).dir().dirName()).arg(item.sequence->count) : QFileInfo(path).fileName()});
  item.row->setToolTip(0, QDir::toNativeSeparators(item.path));
  items_.push_back(std::move(item));
  refresh(items_.size() - 1);
  probe(items_.size() - 1);
}

void ConverterPanel::dragEnterEvent(QDragEnterEvent* event) {
  if (event->mimeData()->hasUrls()) event->acceptProposedAction();
}

void ConverterPanel::dropEvent(QDropEvent* event) {
  QStringList paths;
  for (const QUrl& url : event->mimeData()->urls()) if (url.isLocalFile()) paths << url.toLocalFile();
  addFiles(paths);
}

void ConverterPanel::timeSequence(Item& item) {
  if (!item.sequence || !item.info.isObject()) return;
  Object info = item.info.asObject();
  const double fps = sequenceFps_->value(), before = num(item.info, "duration"), duration = item.sequence->count / fps;
  info["fps"] = fps;
  info["frames"] = static_cast<double>(item.sequence->count);
  info["duration"] = duration;
  info["hasAudio"] = false;
  // A chosen part keeps its frames.
  if (before > 0 && (item.trimStart > 0 || item.trimEnd > 0)) { item.trimStart *= duration / before; item.trimEnd *= duration / before; }
  item.info = info;
}

QStringList ConverterPanel::inputArgs(const Item& item, double start) const {
  QStringList args;
  if (start > 0) args << QStringLiteral("-ss") << QString::number(start, 'f', 3);
  if (item.sequence) args << qargs(hap::sequenceOptions(num(item.info, "fps"), item.sequence->start)) << QStringLiteral("-i") << QString::fromStdString(framePattern(*item.sequence));
  else args << QStringLiteral("-i") << item.path;
  return args;
}

// ---------------------------------------------------------------- preview

int ConverterPanel::selected() const {
  for (std::size_t i = 0; i < items_.size(); ++i) if (items_[i].row == list_->currentItem()) return static_cast<int>(i);
  return -1;
}

void ConverterPanel::setTrim(std::size_t index, double start, double end) {
  if (index >= items_.size()) return;
  items_[index].trimStart = std::max(0.0, start);
  items_[index].trimEnd = std::max(0.0, end);
  if (static_cast<int>(index) == selected()) showSelected();
}

void ConverterPanel::showSelected() {
  const int i = selected();
  const bool ready = i >= 0 && !items_[static_cast<std::size_t>(i)].info.isNull() && num(items_[static_cast<std::size_t>(i)].info, "duration") > 0;
  previewBox_->setVisible(ready);
  if (!ready) return;
  const Item& item = items_[static_cast<std::size_t>(i)];
  const double duration = num(item.info, "duration"), end = item.trimEnd > item.trimStart ? std::min(item.trimEnd, duration) : duration;
  range_->setRange(std::min(1.0, item.trimStart / duration), end / duration);
  if (previewItem_ != i) preview(static_cast<std::size_t>(i), item.trimStart > 0 ? item.trimStart : std::min(1.0, duration * 0.25));
  times_->setText(item.trimStart > 0 || end < duration ? tr("%1 of %2 · converting %3 to %4").arg(clock(previewAt_), clock(duration), clock(item.trimStart), clock(end)) : tr("%1 of %2").arg(clock(previewAt_), clock(duration)));
}

void ConverterPanel::preview(std::size_t index, double seconds) {
  if (index >= items_.size() || items_[index].info.isNull() || ffmpeg_.isEmpty()) return;
  const double duration = num(items_[index].info, "duration");
  if (previewItem_ != static_cast<int>(index)) { previewImage_ = {}; picture_->clear(); }
  previewItem_ = static_cast<int>(index);
  // Not past the last frame.
  previewAt_ = std::clamp(seconds, 0.0, std::max(0.0, duration - 1 / std::max(1.0, num(items_[index].info, "fps"))));
  if (selected() == previewItem_) {
    const QSignalBlocker block(position_);
    if (duration > 0 && !position_->isSliderDown()) position_->setValue(static_cast<int>(std::lround(previewAt_ / duration * 1000)));
    showSelected();
  }
  startPreview();
}

// One picture at a time; the last position asked for wins.
void ConverterPanel::startPreview() {
  if (previewProcess_) { previewAgain_ = true; return; }
  previewAgain_ = false;
  const Item& item = items_[static_cast<std::size_t>(previewItem_)];
  auto* process = new QProcess(this);
  previewProcess_ = process;
  connect(process, &QProcess::finished, this, [this, process, index = previewItem_] {
    const QImage image = QImage::fromData(process->readAllStandardOutput(), "PNG");
    process->deleteLater();
    previewProcess_ = nullptr;
    if (index == previewItem_ && !image.isNull()) {
      previewImage_ = image;
      picture_->setPixmap(QPixmap::fromImage(image.scaled(320, 180, Qt::KeepAspectRatio, Qt::SmoothTransformation)));
    }
    if (previewAgain_) startPreview();
  });
  connect(process, &QProcess::errorOccurred, this, [this, process](QProcess::ProcessError error) { if (error == QProcess::FailedToStart) { process->deleteLater(); previewProcess_ = nullptr; } });
  process->start(ffmpeg_, QStringList{QStringLiteral("-hide_banner"), QStringLiteral("-loglevel"), QStringLiteral("error"), QStringLiteral("-nostdin")} + inputArgs(item, previewAt_) +
                              QStringList{QStringLiteral("-map"), QStringLiteral("0:v:0"), QStringLiteral("-frames:v"), QStringLiteral("1"), QStringLiteral("-vf"), QStringLiteral("scale=480:-2:flags=bilinear"),
                                          QStringLiteral("-f"), QStringLiteral("image2pipe"), QStringLiteral("-c:v"), QStringLiteral("png"), QStringLiteral("pipe:1")});
}

// ---------------------------------------------------------------- probing

void ConverterPanel::probe(std::size_t index) {
  Item& item = items_[index];
  if (ffprobe_.isEmpty()) { item.status = Status::Failed; item.error = tr("ffprobe was not found."); refresh(index); return; }
  auto* process = new QProcess(this);
  item.process = process;
  connect(process, &QProcess::finished, this, [this, index, process](int code) {
    process->deleteLater();
    Item& item = items_[index];
    if (item.status != Status::Probing) return;
    try {
      if (code != 0) throw std::runtime_error(QString::fromLocal8Bit(process->readAllStandardError()).trimmed().section(QLatin1Char('\n'), -1).toStdString());
      item.info = hap::probeItem(json::parse(process->readAllStandardOutput().toStdString()));
      timeSequence(item);
    } catch (const std::exception& problem) {
      item.status = Status::Failed;
      item.error = problem.what()[0] ? QString::fromUtf8(problem.what()) : tr("ffprobe cannot read this file.");
      refresh(index);
      pump();
      return;
    }
    if (str(item.info, "alpha") == "channel") checkAlpha(index);
    else { item.status = Status::Ready; refresh(index); pump(); }
    if (!list_->currentItem()) list_->setCurrentItem(item.row);
    else if (selected() == static_cast<int>(index)) showSelected();
  });
  connect(process, &QProcess::errorOccurred, this, [this, index](QProcess::ProcessError error) {
    if (error != QProcess::FailedToStart) return;
    items_[index].status = Status::Failed;
    items_[index].error = tr("ffprobe could not start.");
    refresh(index);
  });
  process->start(ffprobe_, {QStringLiteral("-v"), QStringLiteral("error"), QStringLiteral("-show_streams"), QStringLiteral("-show_format"), QStringLiteral("-of"), QStringLiteral("json"), item.path});
}

// alphaInUse(): sample a few frames a second at low resolution and look for
// alpha below 255. Any failure keeps "channel" (encoded as without alpha).
void ConverterPanel::checkAlpha(std::size_t index) {
  Item& item = items_[index];
  auto* process = new QProcess(this);
  item.process = process;
  const QString rate = num(item.info, "duration") > 10 ? QStringLiteral("2") : QStringLiteral("6");
  const QString measure = QStringLiteral("fps=%1,scale=160:-2:flags=neighbor,format=rgba,alphaextract,signalstats,metadata=print:key=lavfi.signalstats.YMIN:file=-").arg(rate);
  connect(process, &QProcess::readyReadStandardOutput, this, [this, index, process] {
    while (process->canReadLine()) {
      const QString line = QString::fromLatin1(process->readLine()).trimmed();
      if (line.startsWith(QLatin1String("lavfi.signalstats.YMIN=")) && line.section(QLatin1Char('='), 1).toInt() < 255) {
        Object info = items_[index].info.asObject();
        info["alpha"] = "used";
        items_[index].info = info;
        process->kill();  // found: no need to read the rest
      }
    }
  });
  connect(process, &QProcess::finished, this, [this, index, process] {
    process->deleteLater();
    Item& item = items_[index];
    if (item.status != Status::Probing) return;
    item.status = Status::Ready;
    refresh(index);
    pump();
  });
  process->start(ffmpeg_, QStringList{QStringLiteral("-hide_banner"), QStringLiteral("-loglevel"), QStringLiteral("error"), QStringLiteral("-nostdin")} + inputArgs(item) +
                          QStringList{QStringLiteral("-map"), QStringLiteral("0:v:0"), QStringLiteral("-vf"), measure, QStringLiteral("-an"), QStringLiteral("-f"), QStringLiteral("null"), QStringLiteral("-")});
}

void ConverterPanel::convert() {
  if (ffmpeg_.isEmpty()) { emit message(tr("ffmpeg was not found.")); return; }
  const Value normal = hap::normalizeSettings(settings());
  if (str(*normal.find("output"), "mode") == "folder" && folder_.isEmpty()) { emit message(tr("Choose an output folder.")); return; }
  for (std::size_t i = 0; i < items_.size(); ++i) {
    Item& item = items_[i];
    if (item.status != Status::Ready && item.status != Status::Failed && item.status != Status::Cancelled) continue;
    if (item.info.isNull()) continue;  // the probe failed: nothing to encode
    // The part chosen for this item.
    Object settings = normal.asObject();
    settings["trim"] = Object{{"start", item.trimStart}, {"end", item.trimEnd}};
    item.settings = settings;
    item.status = Status::Queued;
    item.progress = 0;
    item.error.clear();
    refresh(i);
  }
  pump();
}

void ConverterPanel::cancel() {
  for (std::size_t i = 0; i < items_.size(); ++i) {
    Item& item = items_[i];
    if (item.status != Status::Queued && item.status != Status::Running) continue;
    item.status = Status::Cancelled;
    if (item.process) item.process->kill();
    refresh(i);
  }
}

// outputPath(): never the source itself, numbered on conflicts.
QString ConverterPanel::freeOutput(const Item& item) const {
  // A sequence is named after its folder and written beside it.
  const QFileInfo source(item.sequence ? QFileInfo(item.path).absolutePath() : item.path);
  const Value& output = *item.settings.find("output");
  const std::string mode = str(output, "mode");
  QDir directory = source.dir();
  if (mode == "subfolder") {
    const std::string label = str(output, "label");
    directory = QDir(directory.filePath(QString::fromStdString(label.empty() ? hap::formatLabel(item.format) : label)));
  } else if (mode == "folder") {
    directory = QDir(QString::fromStdString(str(output, "folder")));
  }
  const QString stem = QString::fromStdString(hap::outputStem((item.sequence ? source.fileName() : source.completeBaseName()).toStdString(), item.settings, item.format));
  for (int number = 1; number < 1000; ++number) {
    const QString candidate = directory.filePath(stem + (number > 1 ? QStringLiteral(" %1").arg(number) : QString()) + QStringLiteral(".mov"));
    const bool taken = std::any_of(items_.begin(), items_.end(), [&](const Item& other) { return &other != &item && other.output.compare(candidate, Qt::CaseInsensitive) == 0 && other.status != Status::Failed; });
    if (QFileInfo(candidate) == source || taken || QFileInfo::exists(candidate)) continue;
    return candidate;
  }
  return {};
}

void ConverterPanel::pump() {
  int running = 0;
  for (const Item& item : items_) running += item.status == Status::Running;
  for (std::size_t i = 0; i < items_.size() && running < kConcurrency; ++i)
    if (items_[i].status == Status::Queued) { start(i); ++running; }
}

void ConverterPanel::start(std::size_t index) {
  Item& item = items_[index];
  item.format = hap::resolveFormat(str(item.settings, "format"), str(item.info, "alpha"));
  item.output = freeOutput(item);
  if (item.output.isEmpty()) { item.status = Status::Failed; item.error = tr("Could not find a free output file name."); refresh(index); return; }
  QDir().mkpath(QFileInfo(item.output).absolutePath());
  const QFileInfo out(item.output);
  const QString temporary = out.dir().filePath(QStringLiteral(".%1.%2.part.mov").arg(out.completeBaseName(), QUuid::createUuid().toString(QUuid::Id128).left(8)));
  std::vector<std::string> args = hap::encodeArgs(item.sequence ? framePattern(*item.sequence) : item.path.toStdString(), num(item.info, "width"), num(item.info, "height"), item.info.find("hasAudio")->asBool(), item.settings, item.format, temporary.toStdString(),
                                                   item.sequence ? hap::sequenceOptions(num(item.info, "fps"), item.sequence->start) : std::vector<std::string>{});
  const int threads = std::max(2, static_cast<int>(QThread::idealThreadCount()) / kConcurrency);
  args.insert(std::find(args.begin(), args.end(), "-c:v"), {"-threads", std::to_string(threads)});
  const Value& trim = *item.settings.find("trim");
  const double start = num(trim, "start"), end = num(trim, "end"), duration = num(item.info, "duration");
  const double total = std::max(0.001, (end > start ? std::min(end, duration ? duration : end) : duration) - start);
  item.status = Status::Running;
  refresh(index);
  auto* process = new QProcess(this);
  item.process = process;
  auto stderrTail = std::make_shared<QByteArray>();
  connect(process, &QProcess::readyReadStandardError, this, [process, stderrTail] { *stderrTail = (*stderrTail + process->readAllStandardError()).right(4000); });
  connect(process, &QProcess::readyReadStandardOutput, this, [this, index, process, total] {
    while (process->canReadLine()) {
      if (const auto seconds = hap::progressSeconds(QString::fromLatin1(process->readLine()).trimmed().toStdString())) {
        items_[index].progress = std::min(0.999, *seconds / total);
        refresh(index);
      }
    }
  });
  connect(process, &QProcess::finished, this, [this, index, process, temporary, stderrTail](int code, QProcess::ExitStatus status) {
    process->deleteLater();
    Item& item = items_[index];
    if (item.status == Status::Running && code == 0 && status == QProcess::NormalExit) {
      // Keep the name free right up to the rename.
      if (QFileInfo::exists(item.output)) item.output = freeOutput(item);
      if (QFile::rename(temporary, item.output)) {
        item.status = Status::Done;
        item.progress = 1;
        emit converted(item.output);
      } else {
        item.status = Status::Failed;
        item.error = tr("Could not write %1.").arg(QDir::toNativeSeparators(item.output));
      }
    } else if (item.status == Status::Running) {
      item.status = Status::Failed;
      const QStringList lines = QString::fromLocal8Bit(*stderrTail).trimmed().split(QLatin1Char('\n'));
      item.error = lines.mid(std::max<qsizetype>(0, lines.size() - 2)).join(QLatin1Char(' ')).trimmed();
      if (item.error.isEmpty()) item.error = tr("FFmpeg exited with %1.").arg(code);
    }
    if (item.status != Status::Done) QFile::remove(temporary);
    refresh(index);
    pump();
  });
  process->start(ffmpeg_, qargs(args));
}

void ConverterPanel::refresh(std::size_t index) {
  const Item& item = items_[index];
  QTreeWidgetItem* row = item.row;
  if (!item.info.isNull()) {
    row->setText(1, QString::fromStdString(str(item.info, "codec")) + (str(item.info, "alpha") == "used" ? tr(" + alpha") : QString()));
    row->setText(2, QStringLiteral("%1×%2").arg(num(item.info, "width")).arg(num(item.info, "height")));
  }
  QString status;
  switch (item.status) {
    case Status::Probing: status = tr("Reading…"); break;
    case Status::Ready: status = tr("Ready"); break;
    case Status::Queued: status = tr("Queued"); break;
    case Status::Running: status = tr("%1% → %2").arg(static_cast<int>(item.progress * 100)).arg(QString::fromStdString(hap::formatLabel(item.format))); break;
    case Status::Done: status = tr("Done: %1").arg(QFileInfo(item.output).fileName()); break;
    case Status::Failed: status = tr("Failed: %1").arg(item.error); break;
    case Status::Cancelled: status = tr("Cancelled"); break;
  }
  row->setText(3, status);
  row->setToolTip(3, item.status == Status::Done ? QDir::toNativeSeparators(item.output) : status);
  cancel_->setEnabled(std::any_of(items_.begin(), items_.end(), [](const Item& other) { return other.status == Status::Queued || other.status == Status::Running; }));
}

}  // namespace prism::ui
