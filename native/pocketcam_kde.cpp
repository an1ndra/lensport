// Lensport KDE / Qt 6 (Widgets + Breeze) frontend.
// All backend state and logic live in libpocketcam-core.so; this file is UI only.
#include "pocketcam_core.hpp"

#include <QApplication>
#include <QButtonGroup>
#include <QCheckBox>
#include <QClipboard>
#include <QComboBox>
#include <QDateTime>
#include <QDockWidget>
#include <QFileDialog>
#include <QFontDatabase>
#include <QMouseEvent>
#include <QResizeEvent>
#include <QFormLayout>
#include <QFrame>
#include <QGridLayout>
#include <QGroupBox>
#include <QHBoxLayout>
#include <QIcon>
#include <QImage>
#include <QLabel>
#include <QLineEdit>
#include <QMainWindow>
#include <QMenu>
#include <QMessageBox>
#include <QPainter>
#include <QPushButton>
#include <QProcess>
#include <QCoreApplication>
#include <QScrollArea>
#include <QSlider>
#include <QStackedWidget>
#include <QStatusBar>
#include <QStyleFactory>
#include <QTabBar>
#include <QTimer>
#include <QToolBar>
#include <QToolButton>
#include <QVBoxLayout>
#include <QWidgetAction>

#include <functional>
#include <memory>

using namespace pocketcam;

static QIcon themeIcon(const char* name) {
    QIcon ic = QIcon::fromTheme(QString::fromLatin1(name));
    if (ic.isNull()) ic = QIcon::fromTheme("breeze");
    return ic;
}

static QLabel* tabLabel(QWidget* parent, QLabel*& out, int pt, bool bold = false) {
    QLabel* l = new QLabel(parent);
    QFont f = l->font();
    f.setPointSize(pt);
    f.setBold(bold);
    l->setFont(f);
    out = l;
    return l;
}

static QFont numericFont(const QWidget* w) {
    QFont f = w->font();
    f.setStyleHint(QFont::Monospace);
    f.setFamily(QFontDatabase::systemFont(QFontDatabase::FixedFont).family());
    return f;
}

// ---------------------------------------------------------------------------------------------
// Viewport: aspect-preserving canvas, OSD chip, grid overlay, auto-hiding control strip
// ---------------------------------------------------------------------------------------------

class ViewportWidget : public QWidget {
public:
    explicit ViewportWidget(QWidget* parent = nullptr) : QWidget(parent) {
        setMouseTracking(true);
        setMinimumSize(320, 220);
        setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Expanding);
        setAutoFillBackground(false);

        osd = new QLabel(this);
        osd->setTextFormat(Qt::RichText);
        osd->setText("<span style=\"color:#2ecc71;\">●</span> LIVE");
        osd->setAttribute(Qt::WA_TransparentForMouseEvents);
        osd->setStyleSheet(
            "QLabel { background-color: rgba(15,15,15,0.78); color: #f2f2f2;"
            " border: 1px solid rgba(255,255,255,0.10); border-radius: 16px; padding: 5px 11px; }");
        QFont of = osd->font();
        of.setPointSize(9);
        osd->setFont(of);

        controls = new QFrame(this);
        controls->setStyleSheet(
            "QFrame { background-color: rgba(15,15,15,0.78); border: 1px solid rgba(255,255,255,0.10);"
            " border-radius: 14px; }"
            "QToolButton { background: transparent; border: none; padding: 6px; border-radius: 8px; }"
            "QToolButton:hover { background-color: rgba(255,255,255,0.12); }"
            "QToolButton:checked { background-color: rgba(255,255,255,0.18); }");
        auto* cl = new QHBoxLayout(controls);
        cl->setContentsMargins(6, 4, 6, 4);
        cl->setSpacing(2);
        auto mk = [&](const char* icon, const char* tip, bool checkable = false) {
            auto* b = new QToolButton(controls);
            b->setIcon(themeIcon(icon));
            b->setIconSize(QSize(18, 18));
            b->setToolTip(QString::fromUtf8(tip));
            b->setAutoRaise(true);
            b->setCheckable(checkable);
            cl->addWidget(b);
            return b;
        };
        btnSnap = mk("camera-photo", "Save snapshot");
        btnTorch = mk("flashlight-off", "Torch", true);
        btnLens = mk("camera-switch", "Switch lens");
        btnFull = mk("view-fullscreen", "Fullscreen");
        btnFit = mk("zoom-fit-best", "Zoom reset");
        controls->hide();
    }

    void setFrame(const QImage& img) { image = img; update(); }
    void clearFrame() { image = QImage(); update(); }
    void setFitContain(bool contain) { fitContain = contain; update(); }
    void setGrid(bool on) { grid = on; update(); }
    void setOsdVisible(bool on) { osdVisible = on; osd->setVisible(on && !osd->text().isEmpty()); }
    void setOsdText(const QString& text) {
        osd->setText(text);
        osd->adjustSize();
        positionOverlays();
        osd->setVisible(osdVisible && !text.isEmpty());
    }
    void setTorchChecked(bool on) { btnTorch->setChecked(on); btnTorch->setIcon(themeIcon(on ? "flashlight-on" : "flashlight-off")); }

protected:
    void resizeEvent(QResizeEvent*) override { positionOverlays(); }
    void paintEvent(QPaintEvent*) override {
        QPainter p(this);
        p.fillRect(rect(), QColor("#0a0a0a"));
        if (!image.isNull()) {
            p.setRenderHint(QPainter::SmoothPixmapTransform, true);
            QSize is = image.size();
            if (fitContain) {
                QSize sz = is.scaled(size(), Qt::KeepAspectRatio);
                QRect target((width() - sz.width()) / 2, (height() - sz.height()) / 2, sz.width(), sz.height());
                p.drawImage(target, image);
            } else {
                double sx = (double)width() / is.width(), sy = (double)height() / is.height();
                double s = std::max(sx, sy);
                int sw = (int)(width() / s), sh = (int)(height() / s);
                QRect src((is.width() - sw) / 2, (is.height() - sh) / 2, sw, sh);
                p.drawImage(rect(), image, src);
            }
        }
        if (grid && !image.isNull()) {
            QColor c = palette().color(QPalette::WindowText);
            c.setAlpha(90);
            p.setPen(QPen(c, 1));
            for (int i = 1; i <= 2; ++i) {
                double x = width() * i / 3.0, y = height() * i / 3.0;
                p.drawLine(QPointF(x, 0), QPointF(x, height()));
                p.drawLine(QPointF(0, y), QPointF(width(), y));
            }
        }
    }
    void mouseMoveEvent(QMouseEvent* ev) override {
        QWidget::mouseMoveEvent(ev);
        showControls();
    }
    void leaveEvent(QEvent*) override { controls->hide(); }

private:
    void positionOverlays() {
        osd->adjustSize();
        osd->move(12, 12);
        controls->adjustSize();
        controls->move((width() - controls->width()) / 2, height() - controls->height() - 14);
    }
    void showControls() {
        controls->adjustSize();
        controls->move((width() - controls->width()) / 2, height() - controls->height() - 14);
        controls->show();
        controls->raise();
        if (hideTimer) hideTimer->stop();
        hideTimer = new QTimer(this);
        hideTimer->setSingleShot(true);
        connect(hideTimer, &QTimer::timeout, this, [this]() { controls->hide(); });
        hideTimer->start(2000);
    }

    QImage image;
    bool fitContain = true, grid = false, osdVisible = true;
    QLabel* osd = nullptr;
    QFrame* controls = nullptr;
    QTimer* hideTimer = nullptr;
public:
    QToolButton *btnSnap = nullptr, *btnTorch = nullptr, *btnLens = nullptr, *btnFull = nullptr, *btnFit = nullptr;
};

// ---------------------------------------------------------------------------------------------
// Main window
// ---------------------------------------------------------------------------------------------

class MainWindow : public QMainWindow, public CoreListener {
public:
    MainWindow(const std::string& initial_url, const std::string& initial_token, bool auto_connect, bool usb)
        : initial_url_(initial_url), initial_token_(initial_token), auto_connect_(auto_connect), usb_(usb) {
        setWindowTitle("Lensport");
        {
            QString iconPath = QCoreApplication::applicationDirPath() + "/../linux/icons/hicolor/256x256/apps/pocketcam.png";
            QIcon appIcon(iconPath);
            setWindowIcon(appIcon.isNull() ? themeIcon("camera-web") : appIcon);
        }
        resize(1280, 800);
        setMinimumSize(900, 600);
        core_ = std::make_unique<Core>();
        core_->set_listener(this);
        core_->set_dispatcher([](std::function<void()> fn) {
            QMetaObject::invokeMethod(qApp, std::move(fn), Qt::QueuedConnection);
        });
        buildUi();
        // First state refresh then start the backend.
        refresh();
        core_->start(initial_url_, initial_token_, auto_connect_, usb_);
    }

    ~MainWindow() override {
        core_->shutdown();
    }

    // ---- CoreListener (all called on the Qt UI thread via queued invoke)
    void on_core_state() override { refresh(); }
    void on_core_frame(const std::shared_ptr<const Frame>& f) override {
        QImage img(f->rgba.data(), f->width, f->height, f->width * 4, QImage::Format_RGBA8888);
        viewport_->setFrame(img.copy());
    }
    void on_core_toast(const std::string& title, const std::string& button_label,
                       const std::string& action, const std::string& arg) override {
        if (!statusBarMessage_.isEmpty()) statusBar()->clearMessage();
        statusBar()->showMessage(QString::fromStdString(title), 5000);
        if (action == "open_folder" && !button_label.empty()) {
            lastSnapshotDir = QString::fromStdString(arg);
        }
    }
    void on_core_entries(const std::string& url, const std::string& token, bool set_url, bool set_token) override {
        entriesUpdating = true;
        if (set_url) {
            popUrl->setText(QString::fromStdString(url));
            pageUrl->setText(QString::fromStdString(url));
        }
        if (set_token) {
            popToken->setText(QString::fromStdString(token));
            pageToken->setText(QString::fromStdString(token));
        }
        entriesUpdating = false;
    }
    void on_core_vcam_details() override { showVcamDetails(); }

private:
    // ---- helpers
    QLabel* makeLabel(const QString& text, bool dim = false, int pt = 0) {
        auto* l = new QLabel(text);
        if (dim) {
            QPalette pal = l->palette();
            pal.setColor(QPalette::WindowText, pal.color(QPalette::PlaceholderText));
            l->setPalette(pal);
        }
        if (pt > 0) {
            QFont f = l->font(); f.setPointSize(pt); l->setFont(f);
        }
        return l;
    }
    QToolButton* toolButton(const char* icon, const QString& tip, bool checkable = false) {
        auto* b = new QToolButton(this);
        b->setIcon(themeIcon(icon));
        b->setIconSize(QSize(18, 18));
        b->setToolTip(tip);
        b->setAutoRaise(true);
        b->setCheckable(checkable);
        return b;
    }
    QWidget* groupWithLayout(const QString& title, QLayout*& out) {
        auto* g = new QGroupBox(title, this);
        // Modern Plasma/Kdenlive look: left-aligned bold section label on a flat card.
        g->setStyleSheet(
            "QGroupBox { font-weight: 600; border: 1px solid palette(mid); border-radius: 8px;"
            " margin-top: 9px; padding-top: 4px; background-color: palette(base); }"
            "QGroupBox::title { subcontrol-origin: margin; subcontrol-position: top left;"
            " left: 10px; padding: 0 4px; }");
        g->setFlat(false);
        auto* v = new QVBoxLayout(g);
        v->setContentsMargins(10, 12, 10, 10);
        v->setSpacing(6);
        out = v;
        return g;
    }
    QWidget* row(const QString& title, const QString& sub, QWidget* suffix = nullptr) {
        auto* w = new QWidget(this);
        auto* h = new QHBoxLayout(w);
        h->setContentsMargins(4, 4, 4, 4);
        auto* col = new QVBoxLayout();
        col->setSpacing(1);
        col->addWidget(makeLabel(title));
        if (!sub.isEmpty()) col->addWidget(makeLabel(sub, true));
        h->addLayout(col, 1);
        if (suffix) h->addWidget(suffix);
        return w;
    }
    void showVcamDetails() {
        QMessageBox::information(this, "Virtual camera unavailable",
            "The v4l2loopback kernel module is not loaded. Load it once with:\n\n"
            "sudo modprobe v4l2loopback exclusive_caps=1 card_label=\"Lensport\" video_nr=10\n"
            "sudo chmod a+rw /dev/video10\n\n"
            "Then turn Virtual Camera on again. OBS and Meet will list “Lensport”.");
    }
    void copyText(const QString& text) {
        if (text.isEmpty()) return;
        QApplication::clipboard()->setText(text);
        statusBar()->showMessage("Copied to clipboard", 2500);
    }

    void buildUi() {
        // ---- Header toolbar (single full-width tool bar)
        auto* tb = addToolBar("Lensport");
        tb->setMovable(false);
        tb->setFloatable(false);
        tb->setContextMenuPolicy(Qt::PreventContextMenu);
        tb->setStyleSheet("QToolBar { border: none; padding: 0px; margin: 0px; spacing: 0px; }");
        auto* header = new QWidget(tb);
        header->setFixedHeight(36);
        auto* hl = new QHBoxLayout(header);
        hl->setContentsMargins(8, 1, 8, 1);
        hl->setSpacing(6);

        auto* brandIcon = new QLabel(header);
        brandIcon->setPixmap(themeIcon("camera-web").pixmap(20, 20));
        hl->addWidget(brandIcon);
        auto* brand = new QLabel("Lensport", header);
        QFont bf = brand->font(); bf.setBold(true); bf.setPointSize(bf.pointSize() + 1); brand->setFont(bf);
        hl->addWidget(brand);

        statusPill = new QToolButton(header);
        statusPill->setToolButtonStyle(Qt::ToolButtonTextOnly);
        statusPill->setPopupMode(QToolButton::InstantPopup);
        statusPill->setText("● Offline");
        statusPill->setToolTip("Connection details");
        statusPill->setStyleSheet("QToolButton { padding: 4px 10px; border-radius: 13px; }");
        buildConnectionMenu();
        hl->addWidget(statusPill);

        hl->addStretch(1);

        // Viewport toggles
        fitToggle = toolButton("zoom-fit-best", "Fit / fill viewport", true);
        fitToggle->setChecked(true);
        gridToggle = toolButton("view-grid", "Safe-area / grid overlay", true);
        osdToggle = toolButton("video-display", "Telemetry OSD", true);
        osdToggle->setChecked(true);
        hl->addWidget(fitToggle);
        hl->addWidget(gridToggle);
        hl->addWidget(osdToggle);
        hl->addStretch(1);

        // Quick actions
        headerVcam = toolButton("video-display", "Virtual camera (/dev/video10)", true);
        headerSnap = toolButton("camera-photo", "Save snapshot");
        headerTorch = toolButton("flashlight-off", "Torch", true);
        headerLens = toolButton("camera-switch", "Switch lens");
        inspectorToggle = toolButton("sidebar-show", "Toggle inspector sidebar", true);
        inspectorToggle->setChecked(true);
        hl->addWidget(headerVcam);
        hl->addWidget(headerSnap);
        hl->addWidget(headerTorch);
        hl->addWidget(headerLens);
        hl->addWidget(inspectorToggle);
        tb->addWidget(header);

        // ---- Central workspace
        auto* central = new QWidget(this);
        auto* cv = new QVBoxLayout(central);
        cv->setContentsMargins(0, 0, 0, 0);
        cv->setSpacing(0);

        banner = new QFrame(central);
        banner->setFrameShape(QFrame::StyledPanel);
        banner->setAutoFillBackground(true);
        QPalette bp = banner->palette();
        bp.setColor(QPalette::Window, bp.color(QPalette::AlternateBase));
        banner->setPalette(bp);
        auto* bl = new QHBoxLayout(banner);
        bl->setContentsMargins(10, 6, 10, 6);
        bannerLabel = makeLabel("", false);
        bannerBtn = new QPushButton(banner);
        bl->addWidget(bannerLabel, 1);
        bl->addWidget(bannerBtn);
        banner->hide();
        cv->addWidget(banner);

        pages = new QStackedWidget(central);
        cv->addWidget(pages, 1);

        // Disconnected page
        auto* disc = new QWidget(pages);
        auto* dl = new QVBoxLayout(disc);
        dl->setAlignment(Qt::AlignCenter);
        auto* dcard = new QWidget(disc);
        dcard->setMaximumWidth(420);
        auto* dv = new QVBoxLayout(dcard);
        dv->setSpacing(8);
        auto* dicon = new QLabel(dcard);
        dicon->setPixmap(themeIcon("camera-web").pixmap(64, 64));
        dicon->setAlignment(Qt::AlignCenter);
        dv->addWidget(dicon);
        auto* dtitle = new QLabel("Connect to Lensport", dcard);
        QFont dtf = dtitle->font(); dtf.setPointSize(dtf.pointSize() + 4); dtf.setBold(true); dtitle->setFont(dtf);
        dtitle->setAlignment(Qt::AlignCenter);
        dv->addWidget(dtitle);
        auto* ddesc = new QLabel("Use your Android phone as a camera over USB, Wi-Fi or wired LAN.", dcard);
        ddesc->setWordWrap(true);
        ddesc->setAlignment(Qt::AlignCenter);
        dv->addWidget(ddesc);
        dv->addWidget(makeLabel("Server URL", true));
        pageUrl = new QLineEdit(dcard);
        pageUrl->setPlaceholderText("http://192.168.1.42:8080");
        dv->addWidget(pageUrl);
        dv->addWidget(makeLabel("Pairing code", true));
        auto* ptrow = new QHBoxLayout();
        pageToken = new QLineEdit(dcard);
        pageToken->setPlaceholderText("6 characters");
        ptrow->addWidget(pageToken, 1);
        auto* pcopy = toolButton("edit-copy", "Copy pairing code");
        ptrow->addWidget(pcopy);
        dv->addLayout(ptrow);
        auto* dbtns = new QHBoxLayout();
        dbtns->addStretch();
        pageDetect = new QPushButton(themeIcon("view-refresh"), "Detect", dcard);
        pageConnect = new QPushButton(themeIcon("network-connect"), "Connect", dcard);
        pageConnect->setDefault(true);
        dbtns->addWidget(pageDetect);
        dbtns->addWidget(pageConnect);
        dbtns->addStretch();
        dv->addLayout(dbtns);
        pageStatus = makeLabel("", true);
        pageStatus->setAlignment(Qt::AlignCenter);
        pageStatus->setWordWrap(true);
        dv->addWidget(pageStatus);
        dl->addWidget(dcard);
        pages->addWidget(disc);

        // Connecting page
        auto* conn = new QWidget(pages);
        auto* cl = new QVBoxLayout(conn);
        cl->setAlignment(Qt::AlignCenter);
        connectingLabel = makeLabel("Connecting…");
        QFont cf = connectingLabel->font(); cf.setPointSize(cf.pointSize() + 3); connectingLabel->setFont(cf);
        connectingLabel->setAlignment(Qt::AlignCenter);
        cl->addWidget(connectingLabel);
        auto* cancel = new QPushButton("Cancel", conn);
        cancel->setSizePolicy(QSizePolicy::Fixed, QSizePolicy::Fixed);
        cl->addWidget(cancel, 0, Qt::AlignCenter);
        pages->addWidget(conn);

        // Error page
        auto* err = new QWidget(pages);
        auto* el = new QVBoxLayout(err);
        el->setAlignment(Qt::AlignCenter);
        errorLabel = makeLabel("");
        errorLabel->setWordWrap(true);
        errorLabel->setAlignment(Qt::AlignCenter);
        errorLabel->setMaximumWidth(520);
        el->addWidget(errorLabel);
        auto* retry = new QPushButton(themeIcon("view-refresh"), "Retry", err);
        retry->setSizePolicy(QSizePolicy::Fixed, QSizePolicy::Fixed);
        el->addWidget(retry, 0, Qt::AlignCenter);
        pages->addWidget(err);

        // Video page
        viewport_ = new ViewportWidget(pages);
        pages->addWidget(viewport_);

        setCentralWidget(central);

        // ---- Inspector dock
        dock_ = new QDockWidget("Inspector", this);
        dock_->setObjectName("inspectorDock");
        dock_->setAllowedAreas(Qt::RightDockWidgetArea);
        dock_->setFeatures(QDockWidget::DockWidgetClosable | QDockWidget::DockWidgetMovable);
        dock_->setMinimumWidth(360);
        dock_->setMaximumWidth(420);

        auto* dockBox = new QWidget(dock_);
        auto* dbl = new QVBoxLayout(dockBox);
        dbl->setContentsMargins(0, 0, 0, 0);
        dbl->setSpacing(0);
        tabs = new QTabBar(dockBox);
        tabs->setExpanding(false);
        tabs->setDrawBase(false);
        tabs->addTab("Stream");
        tabs->addTab("Camera");
        tabs->addTab("Image");
        tabs->addTab("Output");
        dbl->addWidget(tabs);

        tabStack = new QStackedWidget(dockBox);
        dbl->addWidget(tabStack, 1);
        tabStack->addWidget(buildStreamTab());
        tabStack->addWidget(buildCameraTab());
        tabStack->addWidget(buildImageTab());
        tabStack->addWidget(buildOutputTab());
        dock_->setWidget(dockBox);
        addDockWidget(Qt::RightDockWidgetArea, dock_);

        // ---- Status bar
        statusBar()->setMinimumHeight(26);
        vcamStatus = makeLabel("Virtual cam: /dev/video10 (inactive)", true, 0);
        vcamStatus->setMinimumWidth(240);
        statusBar()->addWidget(vcamStatus);
        auto* rightWrap = new QWidget(statusBar());
        auto* rl = new QHBoxLayout(rightWrap);
        rl->setContentsMargins(0, 1, 6, 1);
        rl->setSpacing(14);
        bottomDir = makeLabel("", true);
        bottomDir->setMinimumWidth(150);
        bottomLatency = makeLabel("— ms", true);
        bottomLatency->setMinimumWidth(54);
        bottomLatency->setAlignment(Qt::AlignRight | Qt::AlignVCenter);
        bottomLatency->setFont(numericFont(bottomLatency));
        rl->addWidget(bottomDir);
        rl->addWidget(bottomLatency);
        statusBar()->addPermanentWidget(rightWrap);

        // ---- wiring
        auto syncEntries = [this](QLineEdit* a, QLineEdit* b) {
            connect(a, &QLineEdit::textChanged, this, [this, a, b](const QString& t) {
                if (entriesUpdating) return;
                entriesUpdating = true;
                b->setText(t);
                entriesUpdating = false;
            });
        };
        syncEntries(popUrl, pageUrl);
        syncEntries(pageUrl, popUrl);
        syncEntries(popToken, pageToken);
        syncEntries(pageToken, popToken);

        connect(pcopy, &QToolButton::clicked, this, [this]() { copyText(pageToken->text().trimmed()); });
        connect(popCopy, &QToolButton::clicked, this, [this]() { copyText(popToken->text().trimmed()); });
        connect(pageDetect, &QPushButton::clicked, this, [this]() { core_->detect(true); });
        connect(popDetect, &QToolButton::clicked, this, [this]() { popMenu->close(); core_->detect(true); });
        connect(pageConnect, &QPushButton::clicked, this, [this]() { core_->connect(pageUrl->text().toStdString(), pageToken->text().toStdString()); });
        connect(popConnect, &QToolButton::clicked, this, [this]() { popMenu->close(); core_->connect(popUrl->text().toStdString(), popToken->text().toStdString()); });
        connect(popDisconnect, &QToolButton::clicked, this, [this]() { popMenu->close(); core_->disconnect(); });
        connect(cancel, &QPushButton::clicked, this, [this]() { core_->disconnect(); });
        connect(retry, &QPushButton::clicked, this, [this]() { core_->reconnect(); });

        connect(fitToggle, &QToolButton::toggled, this, [this](bool on) { viewport_->setFitContain(on); });
        connect(gridToggle, &QToolButton::toggled, this, [this](bool on) { viewport_->setGrid(on); });
        connect(osdToggle, &QToolButton::toggled, this, [this](bool on) { viewport_->setOsdVisible(on); });

        connect(headerVcam, &QToolButton::toggled, this, [this](bool on) { if (!updating) core_->set_virtual_camera(on); });
        connect(headerSnap, &QToolButton::clicked, this, [this]() { core_->save_snapshot(); });
        connect(viewport_->btnSnap, &QToolButton::clicked, this, [this]() { core_->save_snapshot(); });
        connect(headerTorch, &QToolButton::toggled, this, [this](bool on) { if (!updating) core_->set_torch(on); });
        connect(viewport_->btnTorch, &QToolButton::toggled, this, [this](bool on) { if (!updating) core_->set_torch(on); });
        connect(headerLens, &QToolButton::clicked, this, [this]() { core_->switch_camera(); });
        connect(viewport_->btnLens, &QToolButton::clicked, this, [this]() { core_->switch_camera(); });
        connect(viewport_->btnFull, &QToolButton::clicked, this, [this]() {
            if (isFullScreen()) showNormal(); else showFullScreen();
        });
        connect(viewport_->btnFit, &QToolButton::clicked, this, [this]() { resetZoom(); });
        connect(inspectorToggle, &QToolButton::toggled, this, [this](bool on) { dock_->setVisible(on); });
        connect(dock_, &QDockWidget::visibilityChanged, this, [this](bool vis) {
            QSignalBlocker b(inspectorToggle);
            inspectorToggle->setChecked(vis);
        });
        connect(tabs, &QTabBar::currentChanged, this, [this](int idx) { tabStack->setCurrentIndex(idx); });
        connect(bannerBtn, &QPushButton::clicked, this, [this]() {
            if (bannerMode == 1) core_->reconnect();
            else if (bannerMode == 2) showVcamDetails();
        });
        connect(blurCheck, &QCheckBox::toggled, this, [this](bool on) { if (!updating) core_->set_blur(on); });
    }

    void buildConnectionMenu() {
        popMenu = new QMenu(this);
        auto* w = new QWidget(popMenu);
        auto* v = new QVBoxLayout(w);
        v->setContentsMargins(12, 12, 12, 12);
        v->setSpacing(6);
        auto* title = new QLabel("Connection", w);
        QFont tf = title->font(); tf.setBold(true); title->setFont(tf);
        v->addWidget(title);
        v->addWidget(makeLabel("Server URL", true));
        popUrl = new QLineEdit(w);
        popUrl->setPlaceholderText("http://192.168.1.42:8080");
        popUrl->setMinimumWidth(300);
        v->addWidget(popUrl);
        v->addWidget(makeLabel("Pairing code", true));
        auto* tr = new QHBoxLayout();
        popToken = new QLineEdit(w);
        popToken->setPlaceholderText("6 characters");
        tr->addWidget(popToken, 1);
        popCopy = toolButton("edit-copy", "Copy pairing code");
        tr->addWidget(popCopy);
        v->addLayout(tr);
        auto* br = new QHBoxLayout();
        popDetect = new QPushButton(themeIcon("view-refresh"), "Detect", w);
        popConnect = new QPushButton(themeIcon("network-connect"), "Connect", w);
        popDisconnect = new QPushButton(themeIcon("camera-web"), "Disconnect", w);
        br->addWidget(popDetect);
        br->addWidget(popConnect);
        br->addWidget(popDisconnect);
        v->addLayout(br);
        auto* sep = new QFrame(w);
        sep->setFrameShape(QFrame::HLine);
        sep->setFrameShadow(QFrame::Sunken);
        v->addWidget(sep);
        auto* grid = new QGridLayout();
        grid->setHorizontalSpacing(16);
        grid->setVerticalSpacing(3);
        auto addDiag = [&](int row, const QString& name, QLabel*& val) {
            grid->addWidget(makeLabel(name, true), row, 0);
            val = makeLabel("—");
            val->setAlignment(Qt::AlignRight | Qt::AlignVCenter);
            grid->addWidget(val, row, 1);
        };
        addDiag(0, "Latency", popLatency);
        addDiag(1, "Transport", popTransport);
        addDiag(2, "Stream codec", popCodec);
        v->addLayout(grid);
        auto* wa = new QWidgetAction(popMenu);
        wa->setDefaultWidget(w);
        popMenu->addAction(wa);
        statusPill->setMenu(popMenu);
    }

    // ---- inspector tabs
    QWidget* buildStreamTab() {
        auto* scroll = new QScrollArea(this);
        scroll->setWidgetResizable(true);
        scroll->setFrameShape(QFrame::NoFrame);
        auto* content = new QWidget(scroll);
        auto* v = new QVBoxLayout(content);
        v->setContentsMargins(10, 10, 10, 12);
        v->setSpacing(10);

        QLayout* tl = nullptr;
        auto* tele = groupWithLayout("Telemetry", tl);
        auto* grid = new QGridLayout();
        grid->setHorizontalSpacing(16);
        tl->addItem(grid);
        const char* caps[3] = {"Viewers", "Frame Rate", "Resolution"};
        for (int i = 0; i < 3; ++i) {
            auto* colW = new QWidget(tele);
            auto* col = new QVBoxLayout(colW);
            col->setContentsMargins(0, 0, 0, 0);
            QLabel* val = new QLabel("—", colW);
            QFont vf = val->font(); vf.setPointSize(vf.pointSize() + 5); vf.setBold(true);
            val->setFont(vf);
            val->setFont(numericFont(val));
            QLabel* cap = makeLabel(caps[i], true);
            cap->setParent(colW);
            col->addWidget(val);
            col->addWidget(cap);
            if (i == 0) { teleViewers = val; teleViewersCap = cap; }
            else if (i == 1) teleFps = val;
            else teleRes = val;
            grid->addWidget(colW, 0, i);
        }
        v->addWidget(tele);

        QLayout* sl = nullptr;
        auto* sg = groupWithLayout("Stream", sl);
        qualityCombo = new QComboBox(sg);
        qualityCombo->addItems({"480p", "720p", "1080p", "4K"});
        qualityRow = row("Max Quality", "Negotiated: —", qualityCombo);
        sl->addWidget(qualityRow);
        fpsCombo = new QComboBox(sg);
        fpsCombo->addItems({"15 fps", "20 fps", "30 fps", "60 fps"});
        sl->addWidget(row("Frame Rate Limit", "", fpsCombo));
        v->addWidget(sg);

        QLayout* trl = nullptr;
        auto* tg = groupWithLayout("Transport Info", trl);
        trl->addWidget(row("Protocol", "MJPEG over HTTP"));
        bitrateRow = row("Bitrate", "—");
        droppedRow = row("Dropped frames", "0");
        trl->addWidget(bitrateRow);
        trl->addWidget(droppedRow);
        v->addWidget(tg);
        v->addStretch(1);

        scroll->setWidget(content);

        connect(qualityCombo, QOverload<int>::of(&QComboBox::currentIndexChanged), this, [this](int idx) {
            if (!updating) core_->set_quality_index(idx);
        });
        connect(fpsCombo, QOverload<int>::of(&QComboBox::currentIndexChanged), this, [this](int idx) {
            static const int vals[4] = {15, 20, 30, 60};
            if (!updating && idx >= 0 && idx < 4) core_->set_fps_value(vals[idx]);
        });
        return scroll;
    }

    QWidget* buildCameraTab() {
        auto* scroll = new QScrollArea(this);
        scroll->setWidgetResizable(true);
        scroll->setFrameShape(QFrame::NoFrame);
        auto* content = new QWidget(scroll);
        auto* v = new QVBoxLayout(content);
        v->setContentsMargins(10, 10, 10, 12);
        v->setSpacing(10);
        QLayout* gl = nullptr;
        auto* g = groupWithLayout("Camera", gl);

        lensHolder = new QWidget(g);
        auto* lh = new QHBoxLayout(lensHolder);
        lh->setContentsMargins(0, 0, 0, 0);
        lensLayout = lh;
        gl->addWidget(row("Lens", "", lensHolder));

        torchCheck = new QCheckBox("Torch", g);
        torchSub = makeLabel("Unavailable", true);
        auto* tw = new QWidget(g);
        auto* twh = new QHBoxLayout(tw); twh->setContentsMargins(4, 4, 4, 4);
        auto* twv = new QVBoxLayout(); twv->addWidget(torchCheck); twv->addWidget(torchSub);
        twh->addLayout(twv, 1);
        gl->addWidget(tw);

        focusBtn = new QPushButton("Focus", g);
        focusSub = makeLabel("Ready", true);
        auto* fw = new QWidget(g);
        auto* fwh = new QHBoxLayout(fw); fwh->setContentsMargins(4, 4, 4, 4);
        auto* fwv = new QVBoxLayout(); fwv->addWidget(makeLabel("Autofocus")); fwv->addWidget(focusSub);
        fwh->addLayout(fwv, 1);
        fwh->addWidget(focusBtn);
        gl->addWidget(fw);

        faceCheck = new QCheckBox("Face Auto", g);
        faceSub = makeLabel("Searching", true);
        auto* fw2 = new QWidget(g);
        auto* fw2h = new QHBoxLayout(fw2); fw2h->setContentsMargins(4, 4, 4, 4);
        auto* fw2v = new QVBoxLayout(); fw2v->addWidget(faceCheck); fw2v->addWidget(faceSub);
        fw2h->addLayout(fw2v, 1);
        gl->addWidget(fw2);

        v->addWidget(g);
        v->addStretch(1);
        scroll->setWidget(content);

        connect(torchCheck, &QCheckBox::toggled, this, [this](bool on) { if (!updating) core_->set_torch(on); });
        connect(faceCheck, &QCheckBox::toggled, this, [this](bool on) { if (!updating) core_->set_face_auto(on); });
        connect(focusBtn, &QPushButton::clicked, this, [this]() { core_->trigger_focus(); });
        return scroll;
    }

    QWidget* buildImageTab() {
        auto* scroll = new QScrollArea(this);
        scroll->setWidgetResizable(true);
        scroll->setFrameShape(QFrame::NoFrame);
        auto* content = new QWidget(scroll);
        auto* v = new QVBoxLayout(content);
        v->setContentsMargins(10, 10, 10, 12);
        v->setSpacing(10);
        QLayout* gl = nullptr;
        auto* g = groupWithLayout("Image", gl);

        blurCheck = new QCheckBox("Background Blur", g);
        blurSub = makeLabel("Off · viewer-side", true);
        auto* bw = new QWidget(g);
        auto* bwl = new QHBoxLayout(bw); bwl->setContentsMargins(4, 4, 4, 4);
        auto* bwv = new QVBoxLayout(); bwv->addWidget(blurCheck); bwv->addWidget(blurSub);
        bwl->addLayout(bwv, 1);
        gl->addWidget(bw);

        blurStrengthHolder = new QWidget(g);
        {
            auto* b = new QVBoxLayout(blurStrengthHolder);
            b->setContentsMargins(4, 4, 4, 4);
            auto* top = new QHBoxLayout();
            top->addWidget(makeLabel("Blur strength"), 1);
            blurStrengthLabel = makeLabel("50%");
            blurStrengthLabel->setFont(numericFont(blurStrengthLabel));
            top->addWidget(blurStrengthLabel);
            blurStrengthReset = toolButton("view-refresh", "Reset blur strength to 50%");
            top->addWidget(blurStrengthReset);
            b->addLayout(top);
            blurStrengthSlider = new QSlider(Qt::Horizontal, blurStrengthHolder);
            blurStrengthSlider->setRange(0, 100);
            blurStrengthSlider->setSingleStep(5);
            blurStrengthSlider->setPageStep(10);
            blurStrengthSlider->setValue(50);
            b->addWidget(blurStrengthSlider);
        }
        gl->addWidget(blurStrengthHolder);

        mirrorCheck = new QCheckBox("Mirror video", g);
        mirrorSub = makeLabel("Off · viewer-side", true);
        auto* mw = new QWidget(g);
        auto* mwl = new QHBoxLayout(mw); mwl->setContentsMargins(4, 4, 4, 4);
        auto* mwv = new QVBoxLayout(); mwv->addWidget(mirrorCheck); mwv->addWidget(mirrorSub);
        mwl->addLayout(mwv, 1);
        gl->addWidget(mw);

        lightingCombo = new QComboBox(g);
        lightingCombo->addItem("Auto");
        gl->addWidget(row("Lighting", "", lightingCombo));

        auto* rotHolder = new QWidget(g);
        auto* rh = new QHBoxLayout(rotHolder); rh->setContentsMargins(0, 0, 0, 0); rh->setSpacing(0);
        rotationGroup = new QButtonGroup(this);
        rotationGroup->setExclusive(true);
        const char* rlabels[4] = {"0°", "90°", "180°", "270°"};
        for (int i = 0; i < 4; ++i) {
            auto* rb = new QPushButton(rlabels[i], rotHolder);
            rb->setCheckable(true);
            rb->setAutoExclusive(true);
            rotationGroup->addButton(rb, i);
            rh->addWidget(rb);
        }
        gl->addWidget(row("Rotation", "", rotHolder));

        brightnessHolder = new QWidget(g);
        {
            auto* b = new QVBoxLayout(brightnessHolder);
            b->setContentsMargins(4, 4, 4, 4);
            auto* top = new QHBoxLayout();
            top->addWidget(makeLabel("Brightness"), 1);
            brightnessLabel = makeLabel("+0.0 EV");
            brightnessLabel->setFont(numericFont(brightnessLabel));
            top->addWidget(brightnessLabel);
            brightnessReset = toolButton("view-refresh", "Reset brightness");
            top->addWidget(brightnessReset);
            b->addLayout(top);
            brightnessSlider = new QSlider(Qt::Horizontal, brightnessHolder);
            brightnessSlider->setRange(-200, 200);
            brightnessSlider->setSingleStep(10);
            brightnessSlider->setPageStep(50);
            brightnessSlider->setValue(0);
            b->addWidget(brightnessSlider);
        }
        gl->addWidget(brightnessHolder);

        zoomHolder = new QWidget(g);
        {
            auto* b = new QVBoxLayout(zoomHolder);
            b->setContentsMargins(4, 4, 4, 4);
            auto* top = new QHBoxLayout();
            top->addWidget(makeLabel("Zoom"), 1);
            zoomLabel = makeLabel("1.0×");
            zoomLabel->setFont(numericFont(zoomLabel));
            top->addWidget(zoomLabel);
            zoomReset = toolButton("view-refresh", "Reset zoom");
            top->addWidget(zoomReset);
            b->addLayout(top);
            zoomSlider = new QSlider(Qt::Horizontal, zoomHolder);
            zoomSlider->setRange(10, 50);
            zoomSlider->setSingleStep(1);
            zoomSlider->setValue(10);
            b->addWidget(zoomSlider);
        }
        gl->addWidget(zoomHolder);
        v->addWidget(g);
        v->addStretch(1);
        scroll->setWidget(content);

        connect(blurCheck, &QCheckBox::toggled, this, [this](bool on) { if (!updating) core_->set_blur(on); });
        connect(blurStrengthSlider, &QSlider::valueChanged, this, [this](int val) {
            blurStrengthLabel->setText(QString("%1%").arg(val));
            if (blurStrengthReset) blurStrengthReset->setEnabled(val != 50);
            if (!updating) core_->set_blur_strength(val);
        });
        connect(blurStrengthReset, &QToolButton::clicked, this, [this]() { blurStrengthSlider->setValue(50); });
        connect(mirrorCheck, &QCheckBox::toggled, this, [this](bool on) {
            if (!updating) core_->set_mirror(on);
        });
        connect(lightingCombo, QOverload<int>::of(&QComboBox::currentIndexChanged), this, [this](int idx) {
            if (!updating) core_->set_lighting_index(idx);
        });
        connect(rotationGroup, QOverload<QAbstractButton*>::of(&QButtonGroup::buttonClicked), this, [this](QAbstractButton* b) {
            if (!updating) core_->set_rotation((rotationGroup->id(b)) * 90);
        });
        connect(brightnessSlider, &QSlider::valueChanged, this, [this](int val) {
            double ev = val / 100.0;
            brightnessLabel->setText(QString::asprintf("%+.1f EV", ev));
            if (brightnessReset) brightnessReset->setEnabled(std::abs(val) > 2);
            if (!updating) {
                double maxEv = core_->state().status.exposureMaxEv > 0 ? core_->state().status.exposureMaxEv : 2.0;
                double minEv = core_->state().status.exposureMinEv < 0 ? core_->state().status.exposureMinEv : -2.0;
                double norm = ev >= 0 ? ev / maxEv : ev / std::abs(minEv);
                QTimer::singleShot(160, this, [this, norm]() { core_->set_brightness_normalized(norm); });
            }
        });
        connect(brightnessReset, &QToolButton::clicked, this, [this]() { brightnessSlider->setValue(0); });
        connect(zoomSlider, &QSlider::valueChanged, this, [this](int val) {
            double ratio = val / 10.0;
            zoomLabel->setText(QString::asprintf("%.1f×", ratio));
            if (zoomReset) zoomReset->setEnabled(val > 10);
            if (!updating) {
                double maxZ = core_->state().status.maxZoom > 1.0 ? core_->state().status.maxZoom : 1.0;
                double norm = maxZ > 1.001 ? std::clamp((ratio - 1.0) / (maxZ - 1.0), 0.0, 1.0) : 0.0;
                QTimer::singleShot(160, this, [this, norm]() { core_->set_zoom_normalized(norm); });
            }
        });
        connect(zoomReset, &QToolButton::clicked, this, [this]() { zoomSlider->setValue(10); });
        return scroll;
    }

    QWidget* buildOutputTab() {
        auto* scroll = new QScrollArea(this);
        scroll->setWidgetResizable(true);
        scroll->setFrameShape(QFrame::NoFrame);
        auto* content = new QWidget(scroll);
        auto* v = new QVBoxLayout(content);
        v->setContentsMargins(10, 10, 10, 12);
        v->setSpacing(10);
        QLayout* gl = nullptr;
        auto* g = groupWithLayout("Output", gl);

        vcamCheck = new QCheckBox("Virtual Camera", g);
        vcamSub = makeLabel("v4l2loopback inactive", true);
        auto* vw = new QWidget(g);
        auto* vwl = new QHBoxLayout(vw); vwl->setContentsMargins(4, 4, 4, 4);
        auto* vwv = new QVBoxLayout(); vwv->addWidget(vcamCheck); vwv->addWidget(vcamSub);
        vwl->addLayout(vwv, 1);
        gl->addWidget(vw);

        auto* chooseBtn = new QPushButton("Choose…", g);
        snapshotDirLabel = makeLabel("", true);
        auto* sw = new QWidget(g);
        auto* swl = new QHBoxLayout(sw); swl->setContentsMargins(4, 4, 4, 4);
        auto* swv = new QVBoxLayout(); swv->addWidget(makeLabel("Snapshot Destination")); swv->addWidget(snapshotDirLabel);
        swl->addLayout(swv, 1);
        swl->addWidget(chooseBtn);
        gl->addWidget(sw);
        v->addWidget(g);

        saveSnapshotBtn = new QPushButton(themeIcon("camera-photo"), "Save Snapshot", content);
        QFont sf = saveSnapshotBtn->font(); sf.setBold(true); saveSnapshotBtn->setFont(sf);
        saveSnapshotBtn->setMinimumHeight(36);
        v->addWidget(saveSnapshotBtn);

        QLayout* dgl = nullptr;
        auto* dg = groupWithLayout("Device Diagnostics", dgl);
        auto diagRow = [&](const QString& title, const QString& value, const char* copyIcon, std::function<void()> onCopy) {
            auto* w = new QWidget(dg);
            auto* h = new QHBoxLayout(w); h->setContentsMargins(4, 4, 4, 4);
            auto* col = new QVBoxLayout();
            col->addWidget(makeLabel(title));
            auto* val = makeLabel(value, true);
            val->setTextInteractionFlags(Qt::TextSelectableByMouse);
            col->addWidget(val);
            h->addLayout(col, 1);
            if (copyIcon) {
                auto* c = toolButton(copyIcon, "Copy");
                connect(c, &QToolButton::clicked, this, onCopy);
                h->addWidget(c);
            }
            dgl->addWidget(w);
            return val;
        };
        diagUrlVal = diagRow("Stream URL", "—", "edit-copy", [this]() { copyText(diagUrlVal->text()); });
        diagTokenVal = diagRow("Pairing code", "—", "edit-copy", [this]() { copyText(diagTokenVal->text()); });
        diagHealthVal = diagRow("Stream health", "Idle", nullptr, [] {});
        v->addWidget(dg);

        QLayout* agl = nullptr;
        auto* ag = groupWithLayout("Application", agl);
        prefUiCombo = new QComboBox(ag);
        prefUiCombo->addItem("GNOME (GTK)");
        prefUiCombo->addItem("KDE (Qt)");
        prefUiCombo->addItem("Low RAM (Legacy X11)");
        agl->addWidget(row("Preferred UI", "Used when launched without --ui", prefUiCombo));
        auto* switchRowW = new QWidget(ag);
        auto* switchRowL = new QHBoxLayout(switchRowW);
        switchRowL->setContentsMargins(4, 4, 4, 4);
        auto* switchCol = new QVBoxLayout();
        switchCol->addWidget(makeLabel("Switch frontend"));
        switchCol->addWidget(makeLabel("Restart Lensport using the Preferred UI", true));
        switchRowL->addLayout(switchCol, 1);
        auto* restartBtn = new QPushButton("Restart", switchRowW);
        switchRowL->addWidget(restartBtn);
        agl->addWidget(switchRowW);
        v->addWidget(ag);
        v->addStretch(1);
        scroll->setWidget(content);

        connect(vcamCheck, &QCheckBox::toggled, this, [this](bool on) { if (!updating) core_->set_virtual_camera(on); });
        connect(saveSnapshotBtn, &QPushButton::clicked, this, [this]() { core_->save_snapshot(); });
        connect(chooseBtn, &QPushButton::clicked, this, [this]() {
            QString dir = QFileDialog::getExistingDirectory(this, "Choose snapshot folder",
                QString::fromStdString(core_->state().snapshot_dir));
            if (!dir.isEmpty()) core_->set_snapshot_dir(dir.toStdString());
        });
        connect(prefUiCombo, QOverload<int>::of(&QComboBox::currentIndexChanged), this, [this](int idx) {
            if (!updating) Core::set_preferred_ui(idx == 2 ? "x11" : idx == 1 ? "qt" : "gtk");
        });
        connect(restartBtn, &QPushButton::clicked, this, [this]() {
            int idx = prefUiCombo->currentIndex();
            std::string ui = idx == 2 ? "x11" : idx == 1 ? "qt" : "gtk";
            Core::set_preferred_ui(ui);
            QString exe = QCoreApplication::applicationDirPath() + "/../pocketcam";
            if (QProcess::startDetached(exe, {QString("--ui=") + QString::fromStdString(ui)})) {
                close();
                qApp->quit();
            } else {
                statusBar()->showMessage("Could not restart Lensport", 4000);
            }
        });
        return scroll;
    }

    // ---- state -> widgets
    void refresh() {
        const CoreState& s = core_->state();
        updating = true;

        // header status pill
        QString endpoint = QString::fromStdString(core_->endpoint());
        if (s.state == ConnState::Streaming) statusPill->setText("● " + endpoint);
        else if (s.state == ConnState::Degraded) statusPill->setText("● " + endpoint);
        else if (s.state == ConnState::Connecting) statusPill->setText("● " + (endpoint.isEmpty() ? QString("Connecting…") : endpoint));
        else statusPill->setText("● Offline");
        bool active_any = s.state == ConnState::Streaming || s.state == ConnState::Degraded || s.state == ConnState::Connecting;
        popConnect->setVisible(!active_any);
        popDisconnect->setVisible(active_any);
        popUrl->setEnabled(!active_any);
        popToken->setEnabled(!active_any);
        popDetect->setEnabled(!active_any && !s.discovering);
        pageDetect->setEnabled(!active_any && !s.discovering);
        pageConnect->setVisible(!active_any);

        // pages
        int page = 0;
        if (s.state == ConnState::Connecting) page = 1;
        else if (s.state == ConnState::Error) page = 2;
        else if (s.state == ConnState::Streaming || s.state == ConnState::Degraded) page = 3;
        pages->setCurrentIndex(page);
        if (s.state == ConnState::Connecting) connectingLabel->setText(QString::fromStdString("Connecting to " + (core_->endpoint().empty() ? std::string("the phone") : core_->endpoint()) + "…"));
        if (s.state == ConnState::Error) errorLabel->setText(QString::fromStdString(s.error_message));
        if (page != 3) viewport_->clearFrame();

        // banner
        if (s.state == ConnState::Degraded) {
            bannerMode = 1;
            bannerLabel->setText(QString::fromStdString(s.degraded_reason.empty() ? "Stream unstable — frames delayed" : s.degraded_reason));
            bannerBtn->setText("Reconnect");
            banner->show();
        } else if (s.state == ConnState::Streaming && !s.vcam_device_ready) {
            bannerMode = 2;
            bannerLabel->setText("Virtual camera unavailable — v4l2loopback module not loaded");
            bannerBtn->setText("Details");
            banner->show();
        } else {
            bannerMode = 0;
            banner->hide();
        }

        // diagnostics/popover
        popLatency->setText(QString::fromStdString(s.latency_ms >= 0 ? std::to_string((int)std::lround(s.latency_ms)) + " ms" : "—"));
        popTransport->setText(QString::fromStdString(core_->transport_name()));
        popCodec->setText("MJPEG");
        bottomLatency->setText(QString::fromStdString(s.latency_ms >= 0 ? std::to_string((int)std::lround(s.latency_ms)) + " ms" : "— ms"));
        bottomDir->setText(QString::fromStdString(core_->stripped_home(s.snapshot_dir)));
        snapshotDirLabel->setText(QString::fromStdString(core_->stripped_home(s.snapshot_dir)));
        diagUrlVal->setText(QString::fromStdString(core_->diag_url().empty() ? "—" : core_->diag_url()));
        diagTokenVal->setText(QString::fromStdString(s.token.empty() ? "—" : s.token));

        // telemetry / OSD
        int viewers = (int)s.status.clients;
        QString fpsText = s.status.fps > 0.05 ? QString::asprintf("%d fps", (int)std::lround(s.status.fps)) : "— fps";
        QString resText = s.status.width > 0 ? QString("%1×%2").arg(s.status.width).arg(s.status.height) : "—";
        teleViewers->setText(QString::number(viewers));
        teleViewersCap->setText(viewers == 1 ? "Viewer" : "Viewers");
        teleFps->setText(fpsText);
        teleRes->setText(resText);
        setDynSubtitle(qualityRow, "Negotiated: " + resText);
        int rotDeg = ((s.status.rotation % 360) + 360) % 360;
        QString osdText = QString::fromUtf8("<span style=\"color:#2ecc71;\">●</span> LIVE&nbsp;&nbsp;") +
                          fpsText + "&nbsp;&nbsp;" + resText + "&nbsp;&nbsp;" +
                          QString("%1 %2").arg(viewers).arg(viewers == 1 ? "Viewer" : "Viewers");
        if (rotDeg != 0) osdText += QString("&nbsp;&nbsp;· Rot %1°").arg(rotDeg);
        viewport_->setOsdText(osdText);
        setDynSubtitle(bitrateRow, s.bitrate_bps >= 1e6 ? QString::asprintf("%.1f Mbps", s.bitrate_bps / 1e6)
                              : s.bitrate_bps > 0 ? QString::asprintf("%.0f kbps", s.bitrate_bps / 1000.0) : "—");
        setDynSubtitle(droppedRow, QString::number(s.dropped_frames));
        QString health = "Idle";
        if (s.state == ConnState::Degraded) health = QString::fromStdString(s.degraded_reason.empty() ? "Degraded" : s.degraded_reason);
        else if (s.state == ConnState::Streaming) {
            health = QString("Stable · %1 ms").arg(s.latency_ms >= 0 ? (int)std::lround(s.latency_ms) : 0);
            if (s.dropped_frames > 0 && s.worker_frames > 0) {
                double pct = 100.0 * (double)s.dropped_frames / (double)(s.dropped_frames + s.worker_frames);
                health += QString::asprintf(" · loss %.1f%%", pct);
            }
        }
        diagHealthVal->setText(health);

        // stream combos
        const char* qkeys[4] = {"low", "medium", "high", "ultra"};
        for (int i = 0; i < 4; ++i) if (s.status.quality == qkeys[i]) qualityCombo->setCurrentIndex(i);
        const int fvals[4] = {15, 20, 30, 60};
        int best = 1, bd = 1000;
        for (int i = 0; i < 4; ++i) { int d = std::abs(fvals[i] - s.status.fpsLimit); if (d < bd) { bd = d; best = i; } }
        fpsCombo->setCurrentIndex(best);

        // lens segmented buttons
        std::string sig;
        for (auto& c : s.status.cameras) sig += c.key + "|";
        if (sig != lensSig) {
            lensSig = sig;
            while (QLayoutItem* item = lensLayout->takeAt(0)) {
                if (item->widget()) item->widget()->deleteLater();
                delete item;
            }
            lensButtons.clear();
            lensGroup = new QButtonGroup(this);
            lensGroup->setExclusive(true);
            for (size_t i = 0; i < s.status.cameras.size(); ++i) {
                std::string key = s.status.cameras[i].key;
                QString label = key == "back" ? "Back" : key == "front" ? "Front" : QString::fromStdString(key);
                auto* b = new QPushButton(label, lensHolder);
                b->setCheckable(true);
                b->setAutoExclusive(true);
                lensGroup->addButton(b, (int)i);
                lensButtons.push_back(b);
                connect(b, &QPushButton::clicked, this, [this, key]() { if (!updating) core_->set_camera(key); });
                lensLayout->addWidget(b);
            }
            lensLayout->addStretch(1);
        }
        for (size_t i = 0; i < s.status.cameras.size() && i < lensButtons.size(); ++i)
            lensButtons[i]->setChecked(s.status.cameras[i].key == s.status.cameraKey);
        lensHolder->setEnabled(streaming() && s.camera_ready && s.status.cameras.size() > 1);

        // torch
        bool torchAvail = s.status.torchAvailable;
        torchCheck->setChecked(s.status.torch && torchAvail);
        setDynSubtitleByRef(torchSub, torchAvail ? (s.status.torch ? "On" : "Off") : "No flash on this lens");
        torchCheck->setEnabled(s.camera_ready && torchAvail);
        torchSub->setEnabled(s.camera_ready && torchAvail);
        headerTorch->setEnabled(s.camera_ready && torchAvail);
        headerTorch->setChecked(s.status.torch && torchAvail);
        viewport_->setTorchChecked(s.status.torch && torchAvail);
        headerTorch->setIcon(themeIcon(s.status.torch ? "flashlight-on" : "flashlight-off"));
        viewport_->btnTorch->setIcon(themeIcon(s.status.torch ? "flashlight-on" : "flashlight-off")); 

        // autofocus / face auto
        QString afSub;
        if (!s.status.autoFocusAvailable) afSub = "Fixed focus";
        else if (s.status.afState == "focusing") afSub = "Focusing…";
        else if (s.status.afState == "focused") afSub = "Focused";
        else if (s.status.afState == "not_focused") afSub = "Not focused";
        else afSub = "Ready";
        setDynSubtitleByRef(focusSub, afSub);
        focusBtn->setEnabled(streaming() && s.status.autoFocusAvailable);
        QString faceSubStr;
        if (!s.status.faceAutoAvailable) faceSubStr = "Not available on this lens";
        else if (!s.status.faceAuto) faceSubStr = "Disabled";
        else if (s.status.faces > 0) faceSubStr = QString("Tracking · %1 face%2").arg(s.status.faces).arg(s.status.faces == 1 ? "" : "s");
        else faceSubStr = "Searching";
        setDynSubtitleByRef(faceSub, faceSubStr);
        faceCheck->setChecked(s.status.faceAuto && s.status.faceAutoAvailable);
        faceCheck->setEnabled(s.camera_ready && s.status.faceAutoAvailable);
        faceSub->setEnabled(s.camera_ready && s.status.faceAutoAvailable);

        // image page
        blurCheck->setChecked(s.blur_enabled);
        blurSub->setText(s.blur_enabled ? "On · viewer-side" : "Off · viewer-side");
        blurStrengthSlider->setValue(s.blur_strength);
        blurStrengthLabel->setText(QString("%1%").arg(s.blur_strength));
        blurStrengthReset->setEnabled(s.blur_strength != 50);
        blurStrengthHolder->setEnabled(s.blur_enabled && streaming());
        mirrorCheck->setChecked(s.mirror);
        mirrorSub->setText(s.mirror ? "On · viewer-side" : "Off · viewer-side");
        std::string lmodeSig;
        for (auto& m : s.status.lightingModes) lmodeSig += m + "|";
        if (!s.status.lightingModes.empty() && lmodeSig != lightingSig) {
            lightingSig = lmodeSig;
            lightingCombo->clear();
            for (auto& m : s.status.lightingModes) {
                QString lbl = QString::fromStdString(m);
                if (lbl == "incandescent") lbl = "Indoor";
                else if (lbl == "daylight") lbl = "Outdoor";
                else if (lbl == "warm_fluorescent") lbl = "Warm white";
                else if (lbl == "cloudy") lbl = "Cloudy";
                else if (lbl == "fluorescent") lbl = "Fluorescent";
                else if (lbl == "twilight") lbl = "Twilight";
                else if (lbl == "shade") lbl = "Shade";
                else if (lbl == "auto") lbl = "Auto";
                lightingCombo->addItem(lbl);
            }
        }
        for (size_t i = 0; i < s.status.lightingModes.size(); ++i)
            if (s.status.lightingModes[i] == s.status.lighting) lightingCombo->setCurrentIndex((int)i);
        lightingCombo->setEnabled(s.camera_ready && !s.status.lightingModes.empty());
        {
            int degIdx = rotDeg == 270 ? 3 : rotDeg == 180 ? 2 : rotDeg == 90 ? 1 : 0;
            if (auto* b = rotationGroup->button(degIdx)) b->setChecked(true);
            rotationGroup->setExclusive(true);
            for (auto* b : rotationGroup->buttons()) b->setEnabled(s.camera_ready);
        }
        {
            double ev = s.status.exposureEv;
            brightnessSlider->setRange((int)std::lround((s.status.exposureMinEv != 0 ? s.status.exposureMinEv : -2.0) * 100),
                                       (int)std::lround((s.status.exposureMaxEv != 0 ? s.status.exposureMaxEv : 2.0) * 100));
            brightnessSlider->setValue((int)std::lround(ev * 100));
            brightnessLabel->setText(QString::asprintf("%+.1f EV", ev));
            brightnessReset->setEnabled(std::abs(ev) > 0.05);
            brightnessSlider->setEnabled(s.camera_ready);
            brightnessHolder->setEnabled(s.camera_ready);
        }
        {
            double maxZ = s.status.maxZoom > 1.0 ? s.status.maxZoom : 1.0;
            zoomSlider->setMaximum((int)std::lround(maxZ * 10));
            zoomSlider->setValue((int)std::lround(s.status.zoomRatio * 10));
            zoomLabel->setText(QString::asprintf("%.1f×", s.status.zoomRatio));
            zoomReset->setEnabled(s.status.zoomRatio > 1.05);
            zoomSlider->setEnabled(s.camera_ready && maxZ > 1.001);
            zoomHolder->setEnabled(s.camera_ready && maxZ > 1.001);
        }

        // output page
        vcamCheck->setChecked(s.vcam_active);
        setDynSubtitleByRef(vcamSub, QString::fromStdString(s.vcam_subtitle));
        vcamCheck->setEnabled(streaming() || s.vcam_active);
        vcamSub->setEnabled(streaming() || s.vcam_active);
        vcamStatus->setText(QString::fromStdString("Virtual cam: " + s.vcam_device + " (" + (s.vcam_active ? "active" : "inactive") + ")"));
        saveSnapshotBtn->setEnabled(streaming() && !s.saving_snapshot);
        headerVcam->setChecked(s.vcam_active);
        headerVcam->setEnabled(streaming() || s.vcam_active);
        headerVcam->setToolTip(s.vcam_active ? "Virtual camera active — click to stop" : "Virtual camera (/dev/video10)");
        headerSnap->setEnabled(streaming() && !s.saving_snapshot);
        for (auto* w : {viewport_->btnSnap}) w->setEnabled(streaming() && !s.saving_snapshot);

        {
            std::string ui = Core::preferred_ui();
            prefUiCombo->setCurrentIndex(ui == "qt" ? 1 : ui == "x11" ? 2 : 0);
        }

        // connecting/disconnected entries + status
        if (!s.page_status.empty()) pageStatus->setText(QString::fromStdString(s.page_status));
        cancelHint:;
        pageStatus->setVisible(s.state == ConnState::Disconnected || s.state == ConnState::Error);

        updating = false;
    }

    void setDynSubtitle(QWidget* rowWidget, const QString& text) {
        // Bitrate / dropped frames rows store their subtitle as the second QLabel child.
        if (!rowWidget) return;
        auto labels = rowWidget->findChildren<QLabel*>(QString(), Qt::FindDirectChildrenOnly);
        if (labels.size() >= 2) {
            labels[1]->setText(text);
            labels[1]->setFont(numericFont(labels[1]));
        }
    }
    void setDynSubtitleByRef(QLabel* l, const QString& text) { if (l) l->setText(text); }
    bool streaming() const { return core_->state().state == ConnState::Streaming || core_->state().state == ConnState::Degraded; }

    void resetZoom() {
        zoomSlider->setValue(10);
        if (isFullScreen()) showNormal();
    }

    std::unique_ptr<Core> core_;
    std::string initial_url_, initial_token_;
    bool auto_connect_ = false, usb_ = false;
    bool updating = false, entriesUpdating = false;
    int bannerMode = 0;
    QString lastSnapshotDir;

    // header
    QToolButton* statusPill = nullptr;
    QMenu* popMenu = nullptr;
    QLineEdit *popUrl = nullptr, *popToken = nullptr;
    QToolButton *popCopy = nullptr;
    QPushButton *popDetect = nullptr, *popConnect = nullptr, *popDisconnect = nullptr;
    QLabel *popLatency = nullptr, *popTransport = nullptr, *popCodec = nullptr;
    QToolButton *fitToggle = nullptr, *gridToggle = nullptr, *osdToggle = nullptr;
    QToolButton *headerVcam = nullptr, *headerSnap = nullptr, *headerTorch = nullptr, *headerLens = nullptr, *inspectorToggle = nullptr;

    // workspace
    QFrame* banner = nullptr;
    QLabel* bannerLabel = nullptr;
    QPushButton* bannerBtn = nullptr;
    QStackedWidget* pages = nullptr;
    QLineEdit *pageUrl = nullptr, *pageToken = nullptr;
    QPushButton *pageDetect = nullptr, *pageConnect = nullptr;
    QLabel *pageStatus = nullptr, *connectingLabel = nullptr, *errorLabel = nullptr;
    ViewportWidget* viewport_ = nullptr;
    QDockWidget* dock_ = nullptr;
    QTabBar* tabs = nullptr;
    QStackedWidget* tabStack = nullptr;

    // stream tab
    QLabel *teleViewers = nullptr, *teleViewersCap = nullptr, *teleFps = nullptr, *teleRes = nullptr;
    QComboBox *qualityCombo = nullptr, *fpsCombo = nullptr;
    QWidget* qualityRow = nullptr;
    QWidget *bitrateRow = nullptr, *droppedRow = nullptr;

    // camera tab
    QWidget* lensHolder = nullptr;
    QHBoxLayout* lensLayout = nullptr;
    QButtonGroup* lensGroup = nullptr;
    std::vector<QPushButton*> lensButtons;
    std::string lensSig;
    QCheckBox* torchCheck = nullptr;
    QLabel* torchSub = nullptr;
    QPushButton* focusBtn = nullptr;
    QLabel* focusSub = nullptr;
    QCheckBox* faceCheck = nullptr;
    QLabel* faceSub = nullptr;

    // image tab
    QCheckBox* blurCheck = nullptr;
    QLabel* blurSub = nullptr;
    QWidget* blurStrengthHolder = nullptr;
    QSlider* blurStrengthSlider = nullptr;
    QLabel* blurStrengthLabel = nullptr;
    QToolButton* blurStrengthReset = nullptr;
    QCheckBox* mirrorCheck = nullptr;
    QLabel* mirrorSub = nullptr;
    QComboBox* lightingCombo = nullptr;
    std::string lightingSig;
    QButtonGroup* rotationGroup = nullptr;
    QWidget *brightnessHolder = nullptr, *zoomHolder = nullptr;
    QSlider *brightnessSlider = nullptr, *zoomSlider = nullptr;
    QLabel *brightnessLabel = nullptr, *zoomLabel = nullptr;
    QToolButton *brightnessReset = nullptr, *zoomReset = nullptr;

    // output tab
    QCheckBox* vcamCheck = nullptr;
    QLabel* vcamSub = nullptr;
    QLabel* snapshotDirLabel = nullptr;
    QPushButton* saveSnapshotBtn = nullptr;
    QLabel *diagUrlVal = nullptr, *diagTokenVal = nullptr, *diagHealthVal = nullptr;
    QComboBox* prefUiCombo = nullptr;

    // status bar
    QLabel *vcamStatus = nullptr, *bottomDir = nullptr, *bottomLatency = nullptr;
    QString statusBarMessage_;
};

int main(int argc, char** argv) {
    std::string initial_url, initial_token;
    bool auto_connect = false, usb = false;
    for (int i = 1; i < argc; ++i) {
        std::string a = argv[i];
        if (a == "--url" && i + 1 < argc) initial_url = argv[++i];
        else if (a == "--token" && i + 1 < argc) initial_token = argv[++i];
        else if (a == "--usb") usb = true;
        else if (a == "--connect") auto_connect = true;
        else if (a == "--version") { printf("Lensport KDE (Qt) 2.0\n"); return 0; }
    }
    QApplication app(argc, argv);
    if (QStyleFactory::create("Breeze")) QApplication::setStyle("Breeze");
    QIcon::setFallbackThemeName("breeze");
    app.setApplicationName("Lensport");
    app.setOrganizationName("Lensport");
    app.setDesktopFileName("com.pocketcam.PocketCam");
    MainWindow win(initial_url, initial_token, auto_connect, usb);
    win.show();
    return app.exec();
}
