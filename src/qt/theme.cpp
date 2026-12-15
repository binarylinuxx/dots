// blxshell's Qt 6 platform theme (QT_QPA_PLATFORMTHEME=blxshell): the palette,
// fonts, icon theme and stylesheet the shell writes to
// $XDG_CONFIG_HOME/blxshell/qt (src/apptheme.cpp), followed while apps run.
// Built on Qt's generic Unix theme, so tray icons and the rest still work.
#if __has_include(<private/qgenericunixtheme_p.h>)  // Qt 6.12 on
#include <private/qgenericunixtheme_p.h>
#else
#include <private/qgenericunixthemes_p.h>
#endif
#include <qpa/qplatformthemeplugin.h>

#include <QApplication>
#include <QEvent>
#include <QMenu>
#include <QWidget>
#include <QDir>
#include <QFile>
#include <QFileSystemWatcher>
#include <QFont>
#include <QPalette>
#include <QSettings>
#include <QTimer>

#include <memory>

namespace blxshell_qt {

QString folder() {
  QString base = qEnvironmentVariable("XDG_CONFIG_HOME");
  if (base.isEmpty()) base = QDir::homePath() + QStringLiteral("/.config");
  return base + QStringLiteral("/blxshell/qt");
}

QStringList icon_paths() {
  QString data_home = qEnvironmentVariable("XDG_DATA_HOME");
  if (data_home.isEmpty()) data_home = QDir::homePath() + QStringLiteral("/.local/share");
  QStringList paths{QDir::homePath() + QStringLiteral("/.icons"), data_home + QStringLiteral("/icons")};
  QString dirs = qEnvironmentVariable("XDG_DATA_DIRS");
  if (dirs.isEmpty()) dirs = QStringLiteral("/usr/local/share:/usr/share");
  for (const QString& dir : dirs.split(QLatin1Char(':'), Qt::SkipEmptyParts)) paths << dir + QStringLiteral("/icons");
  return paths;
}

class Theme final : public QObject, public QGenericUnixTheme {
 public:
  Theme() {
    load();
    // Once the application exists: its stylesheet can be set then.
    QMetaObject::invokeMethod(this, [this] { start(); }, Qt::QueuedConnection);
  }

  const QPalette* palette(Palette type = SystemPalette) const override {
    if (type == SystemPalette && palette_) return palette_.get();
    return QGenericUnixTheme::palette(type);
  }

  const QFont* font(Font type = SystemFont) const override {
    if (type == FixedFont) return fixed_ ? fixed_.get() : QGenericUnixTheme::font(type);
    return font_ ? font_.get() : QGenericUnixTheme::font(type);
  }

  QVariant themeHint(ThemeHint hint) const override {
    switch (hint) {
      case StyleNames:
        return QStringList{style_};
      case SystemIconThemeName:
        if (!icons_.isEmpty()) return icons_;
        break;
      case SystemIconFallbackThemeName:
        return QStringLiteral("hicolor");
      case IconThemeSearchPaths:
        return icon_paths();
      default:
        break;
    }
    return QGenericUnixTheme::themeHint(hint);
  }

#if QT_VERSION >= QT_VERSION_CHECK(6, 5, 0)
  Qt::ColorScheme colorScheme() const override { return dark_ ? Qt::ColorScheme::Dark : Qt::ColorScheme::Light; }
#endif

 private:
  void load() {
    QSettings conf(folder() + QStringLiteral("/theme.conf"), QSettings::IniFormat);
    conf.beginGroup(QStringLiteral("Theme"));
    const QStringList active = conf.value(QStringLiteral("active_colors")).toStringList();
    if (active.isEmpty()) {
      palette_.reset();
    } else {
      auto palette = std::make_unique<QPalette>();
      const auto fill = [&](QPalette::ColorGroup group, const QStringList& colours) {
        for (int role = 0; role < colours.size() && role < QPalette::NColorRoles; ++role)
          if (role != QPalette::NoRole) palette->setColor(group, QPalette::ColorRole(role), QColor(colours[role].trimmed()));
      };
      fill(QPalette::Active, active);
      fill(QPalette::Inactive, conf.value(QStringLiteral("inactive_colors"), active).toStringList());
      fill(QPalette::Disabled, conf.value(QStringLiteral("disabled_colors"), active).toStringList());
      palette_ = std::move(palette);
    }
    const auto font_of = [&](const QString& key) -> std::unique_ptr<QFont> {
      const QString text = conf.value(key).toStringList().join(QLatin1Char(','));
      auto font = std::make_unique<QFont>();
      if (text.isEmpty() || !font->fromString(text)) return nullptr;
      return font;
    };
    font_ = font_of(QStringLiteral("font"));
    fixed_ = font_of(QStringLiteral("fixed_font"));
    icons_ = conf.value(QStringLiteral("icon_theme")).toString();
    style_ = conf.value(QStringLiteral("style"), QStringLiteral("Fusion")).toString();
    dark_ = conf.value(QStringLiteral("dark"), true).toBool();
    QFile qss(folder() + QStringLiteral("/style.qss"));
    stylesheet_ = qss.open(QIODevice::ReadOnly) ? QString::fromUtf8(qss.readAll()) : QString();
  }

  void apply_stylesheet() {
    auto* app = qobject_cast<QApplication*>(QCoreApplication::instance());
    if (app == nullptr) return;
    // Only ever replaces its own: an app's stylesheet is left alone.
    if (!app->styleSheet().isEmpty() && app->styleSheet() != applied_) return;
    app->setStyleSheet(stylesheet_);
    applied_ = stylesheet_;
  }

  // Popups (menus, combo box lists, tooltips) get no window corners of
  // their own: frameless and translucent, the stylesheet's rounding shows.
  bool eventFilter(QObject* object, QEvent* event) override {
    if (event->type() == QEvent::Polish && !applied_.isEmpty()) {
      auto* widget = qobject_cast<QWidget*>(object);
      if (widget != nullptr && widget->isWindow() && !widget->testAttribute(Qt::WA_TranslucentBackground) &&
          (qobject_cast<QMenu*>(widget) != nullptr || widget->inherits("QComboBoxPrivateContainer") ||
           widget->inherits("QTipLabel"))) {
        widget->setAttribute(Qt::WA_TranslucentBackground);
        widget->setWindowFlags(widget->windowFlags() | Qt::FramelessWindowHint | Qt::NoDropShadowWindowHint);
      }
    }
    return QObject::eventFilter(object, event);
  }

  void start() {
    apply_stylesheet();
    QCoreApplication::instance()->installEventFilter(this);
    QDir().mkpath(folder());
    // The shell replaces the files by renaming, so the folder is watched.
    watcher_ = new QFileSystemWatcher({folder()}, this);
    debounce_ = new QTimer(this);
    debounce_->setSingleShot(true);
    debounce_->setInterval(150);
    connect(watcher_, &QFileSystemWatcher::directoryChanged, debounce_, qOverload<>(&QTimer::start));
    connect(debounce_, &QTimer::timeout, this, [this] { reload(); });
  }

  void reload() {
    load();
    if (palette_) QGuiApplication::setPalette(*palette_);
    if (font_) QGuiApplication::setFont(*font_);
    apply_stylesheet();
  }

  std::unique_ptr<QPalette> palette_;
  std::unique_ptr<QFont> font_;
  std::unique_ptr<QFont> fixed_;
  QString icons_;
  QString style_ = QStringLiteral("Fusion");
  bool dark_ = true;
  QString stylesheet_;
  QString applied_;
  QFileSystemWatcher* watcher_ = nullptr;
  QTimer* debounce_ = nullptr;
};

class Plugin : public QPlatformThemePlugin {
  Q_OBJECT
  Q_PLUGIN_METADATA(IID QPlatformThemeFactoryInterface_iid FILE "theme.json")

 public:
  QPlatformTheme* create(const QString& key, const QStringList&) override {
    return key.compare(QStringLiteral("blxshell"), Qt::CaseInsensitive) == 0 ? new Theme : nullptr;
  }
};

}  // namespace blxshell_qt

#include "theme.moc"
