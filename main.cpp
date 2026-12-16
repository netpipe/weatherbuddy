// main.cpp — Canada Daily Temperature Explorer (Qt 5.12, single file)
//
// Loads daily historical temperatures (high/low/mean) for Canadian cities from
// Open-Meteo's free archive API (ERA5 reanalysis, ~1940 until ~5 days ago),
// charts them in two modes, and predicts the next 7 days by blending the
// multi-year normal for the date with recent anomaly persistence.
//
// Requires: Qt 5.12 with the "charts" and "network" modules. No API key.
//
// weather_explorer.pro:
//     QT      += core gui widgets network charts
//     CONFIG  += c++11
//     SOURCES += main.cpp
//
// Note: HTTPS requires OpenSSL at runtime on Linux.

#include <QtWidgets>
#include <QtNetwork>
#include <QtCharts>

#include <cmath>
#include <vector>

QT_CHARTS_USE_NAMESPACE

static const QString kDeg = QString(QChar(0x00B0)) + QStringLiteral("C");

struct City { const char *name; double lat; double lon; };

static const City kCities[] = {
    { "Toronto",      43.6532,  -79.3832 },
    { "Montreal",     45.5017,  -73.5673 },
    { "Vancouver",    49.2827, -123.1207 },
    { "Calgary",      51.0447, -114.0719 },
    { "Edmonton",     53.5461, -113.4938 },
    { "Ottawa",       45.4215,  -75.6972 },
    { "Winnipeg",     49.8951,  -97.1384 },
    { "Quebec City",  46.8139,  -71.2080 },
    { "Halifax",      44.6488,  -63.5752 },
    { "Victoria",     48.4284, -123.3656 },
    { "Saskatoon",    52.1332, -106.6700 },
    { "Regina",       50.4452, -104.6189 },
    { "St. John's",   47.5615,  -52.7126 },
    { "Thunder Bay",  48.3809,  -89.2477 },
    { "Kelowna",      49.8880, -119.4960 },
    { "Whitehorse",   60.7212, -135.0568 },
    { "Yellowknife",  62.4540, -114.3718 },
    { "Iqaluit",      63.7467,  -68.5170 },
};
static const int kCityCount = int(sizeof(kCities) / sizeof(kCities[0]));

struct DayRec   { QDate date; double tmax = 0, tmin = 0, tmean = 0; };
struct Forecast { QDate date; double tmax = 0, tmin = 0, tmean = 0, histMean = 0; };

static inline qreal toMs(const QDate &d) { return QDateTime(d, QTime(0, 0)).toMSecsSinceEpoch(); }
static inline int wrapDoy(int d) { return ((d - 1) % 366 + 366) % 366 + 1; }

static QTableWidgetItem *numItem(double v)
{
    QTableWidgetItem *i = new QTableWidgetItem(QString::number(v, 'f', 1));
    i->setTextAlignment(Qt::AlignRight | Qt::AlignVCenter);
    return i;
}

class ChartView : public QChartView
{
public:
    explicit ChartView(QChart *chart) : QChartView(chart)
    {
        setRenderHint(QPainter::Antialiasing);
    }
protected:
    void wheelEvent(QWheelEvent *e) override                 // wheel = zoom
    {
        if (e->angleDelta().y() > 0) chart()->zoom(0.85);
        else                         chart()->zoom(1.18);
    }
    void mouseDoubleClickEvent(QMouseEvent *e) override      // double-click = reset
    {
        chart()->zoomReset();
        QChartView::mouseDoubleClickEvent(e);
    }
};

class WeatherWindow : public QMainWindow
{
public:
    WeatherWindow();

private:
    // network
    QNetworkAccessManager *m_net = nullptr;
    bool     m_loading = false;
    int      m_cityIndex = 0;
    QString  m_cityName;
    void loadData();
    void onArchiveFinished(QNetworkReply *reply);
    void fetchRecentDays();
    void onRecentFinished(QNetworkReply *reply);
    void mergeDaily(const QJsonObject &daily, const QDate &maxDate);
    void fail(const QString &msg);
    void finalize(const QString &warning = QString());

    // data + math
    QMap<QDate, DayRec> m_merged;
    QVector<DayRec>     m_data;               // sorted by date
    QVector<double>     m_climMean, m_climHi, m_climLo;  // index 1..366
    QVector<Forecast>   m_forecasts;
    double              m_recentAnomaly = 0;
    void computeClimatology();
    void computeForecasts(int n);

    // ui
    QComboBox   *m_cityBox = nullptr, *m_viewBox = nullptr;
    QSpinBox    *m_fromYear = nullptr, *m_toYear = nullptr;
    QCheckBox   *m_chkMax = nullptr, *m_chkMin = nullptr, *m_chkMean = nullptr;
    QPushButton *m_loadBtn = nullptr, *m_exportBtn = nullptr;
    QLabel      *m_info = nullptr;
    QTableWidget*m_table = nullptr;
    QTextBrowser*m_hist = nullptr;
    QChart      *m_chart = nullptr;
    ChartView   *m_view = nullptr;

    void clearChart();
    void buildTimelineChart();
    void buildOverlayChart();
    void updateChart();
    void updatePanel();
    QString historyText(const QDate &d) const;
    void exportCsv();
};

WeatherWindow::WeatherWindow()
    : m_net(new QNetworkAccessManager(this))
{
    setWindowTitle(tr("Canada Daily Temperature Explorer"));

    m_chart = new QChart;
    m_chart->setAnimationOptions(QChart::NoAnimation);
    m_chart->layout()->setContentsMargins(0, 0, 0, 0);
    m_view = new ChartView(m_chart);

    // ---------- left panel ----------
    m_cityBox = new QComboBox;
    for (int i = 0; i < kCityCount; ++i) m_cityBox->addItem(QLatin1String(kCities[i].name));

    const int curYear = QDate::currentDate().year();
    m_fromYear = new QSpinBox; m_fromYear->setRange(1940, curYear); m_fromYear->setValue(curYear - 10);
    m_toYear   = new QSpinBox; m_toYear->setRange(1940, curYear);   m_toYear->setValue(curYear);

    m_loadBtn   = new QPushButton(tr("Load data"));
    m_exportBtn = new QPushButton(tr("Export CSV..."));

    m_viewBox = new QComboBox;
    m_viewBox->addItem(tr("Timeline"));
    m_viewBox->addItem(tr("Year overlay"));

    m_chkMax  = new QCheckBox(tr("High"));  m_chkMax->setChecked(true);
    m_chkMin  = new QCheckBox(tr("Low"));   m_chkMin->setChecked(true);
    m_chkMean = new QCheckBox(tr("Mean"));  m_chkMean->setChecked(true);

    m_info = new QLabel;
    m_info->setWordWrap(true);
    m_info->setTextFormat(Qt::RichText);

    m_table = new QTableWidget(0, 5);
    m_table->setHorizontalHeaderLabels({ tr("Date"), tr("High"), tr("Low"), tr("Mean"), tr("Normal") });
    m_table->verticalHeader()->setVisible(false);
    m_table->setEditTriggers(QAbstractItemView::NoEditTriggers);
    m_table->setAlternatingRowColors(true);
    m_table->horizontalHeader()->setSectionResizeMode(QHeaderView::ResizeToContents);
    m_table->setMinimumHeight(235);

    m_hist = new QTextBrowser;
    m_hist->setFixedHeight(90);

    QLabel *note = new QLabel(tr(
        "Predictor: forecast mean = smoothed multi-year normal for the date, shifted by the "
        "recent anomaly (last 7 days vs. normal), decaying 20%/day. High/low = mean +/- typical "
        "spread for the date. Year overlay shows daily means. Wheel = zoom, double-click = reset."));
    note->setWordWrap(true);
    note->setStyleSheet(QStringLiteral("color:#777; font-size:11px;"));

    QLabel *src = new QLabel(tr("Data: open-meteo.com (ERA5 reanalysis + model data, no API key). "
                                "Archive lags ~5 days; latest days come from the model API."));
    src->setWordWrap(true);
    src->setStyleSheet(QStringLiteral("color:#777; font-size:11px;"));

    QFormLayout *dataForm = new QFormLayout;
    dataForm->addRow(tr("City:"), m_cityBox);
    dataForm->addRow(tr("From year:"), m_fromYear);
    dataForm->addRow(tr("To year:"), m_toYear);
    QHBoxLayout *btnRow = new QHBoxLayout;
    btnRow->addWidget(m_loadBtn);
    btnRow->addWidget(m_exportBtn);
    dataForm->addRow(btnRow);

    QFormLayout *dispForm = new QFormLayout;
    dispForm->addRow(tr("View:"), m_viewBox);
    QHBoxLayout *chkRow = new QHBoxLayout;
    chkRow->addWidget(m_chkMax); chkRow->addWidget(m_chkMin); chkRow->addWidget(m_chkMean);
    dispForm->addRow(tr("Series:"), chkRow);

    QLabel *fcTitle = new QLabel(tr("<b>7-day forecast (built-in predictor)</b>"));
    fcTitle->setTextFormat(Qt::RichText);

    QVBoxLayout *left = new QVBoxLayout;
    left->addLayout(dataForm);
    left->addLayout(dispForm);
    left->addWidget(m_info);
    left->addWidget(fcTitle);
    left->addWidget(m_table);
    left->addWidget(m_hist);
    left->addWidget(note);
    left->addStretch(1);
    left->addWidget(src);

    QWidget *leftPanel = new QWidget;
    leftPanel->setLayout(left);
    leftPanel->setFixedWidth(390);

    QHBoxLayout *root = new QHBoxLayout;
    root->setContentsMargins(6, 6, 6, 6);
    root->addWidget(leftPanel);
    root->addWidget(m_view, 1);
    QWidget *central = new QWidget;
    central->setLayout(root);
    setCentralWidget(central);
    resize(1280, 780);

    connect(m_loadBtn,   &QPushButton::clicked, this, [this] { loadData(); });
    connect(m_exportBtn, &QPushButton::clicked, this, [this] { exportCsv(); });
    connect(m_viewBox, QOverload<int>::of(&QComboBox::currentIndexChanged), this, [this] { updateChart(); });
    connect(m_chkMax,  &QCheckBox::toggled, this, [this] { updateChart(); });
    connect(m_chkMin,  &QCheckBox::toggled, this, [this] { updateChart(); });
    connect(m_chkMean, &QCheckBox::toggled, this, [this] { updateChart(); });

    statusBar()->showMessage(tr("Ready."));
    updateChart();
   // QTimer::singleShot(0, this, [this] { loadData(); });   // auto-load Toronto on start
}

// ------------------------- network -------------------------

void WeatherWindow::loadData()
{
    if (m_loading) return;
    m_loading = true;
    m_loadBtn->setEnabled(false);
    m_merged.clear();
    m_data.clear();
    m_forecasts.clear();
    m_cityIndex = m_cityBox->currentIndex();
    const City &c = kCities[m_cityIndex];
    m_cityName = QLatin1String(c.name);

    int y0 = m_fromYear->value(), y1 = m_toYear->value();
    if (y0 > y1) qSwap(y0, y1);
    const QDate start(y0, 1, 1);
    QDate end(y1, 12, 31);
    if (end > QDate::currentDate()) end = QDate::currentDate();

    statusBar()->showMessage(tr("Fetching historical archive for %1 ...").arg(m_cityName));

    QUrlQuery q;
    q.addQueryItem(QStringLiteral("latitude"),  QString::number(c.lat, 'f', 4));
    q.addQueryItem(QStringLiteral("longitude"), QString::number(c.lon, 'f', 4));
    q.addQueryItem(QStringLiteral("daily"), QStringLiteral(
        "temperature_2m_max,temperature_2m_min,temperature_2m_mean"));
    q.addQueryItem(QStringLiteral("timezone"), QStringLiteral("auto"));
    q.addQueryItem(QStringLiteral("start_date"), start.toString(Qt::ISODate));
    q.addQueryItem(QStringLiteral("end_date"),   end.toString(Qt::ISODate));

    QUrl url(QStringLiteral("https://archive-api.open-meteo.com/v1/archive"));
    url.setQuery(q);
    QNetworkReply *reply = m_net->get(QNetworkRequest(url));
    connect(reply, &QNetworkReply::finished, this, [this, reply] { onArchiveFinished(reply); });
}

void WeatherWindow::onArchiveFinished(QNetworkReply *reply)
{
    reply->deleteLater();
    if (reply->error() != QNetworkReply::NoError) {
        fail(tr("Archive request failed: %1").arg(reply->errorString()));
        return;
    }
    QJsonParseError pe;
    const QJsonDocument doc = QJsonDocument::fromJson(reply->readAll(), &pe);
    const QJsonObject root = doc.object();
    if (root.value(QStringLiteral("error")).toBool()) {
        fail(tr("Data provider error: %1").arg(root.value(QStringLiteral("reason")).toString()));
        return;
    }
    if (!root.contains(QStringLiteral("daily"))) {
        fail(tr("Unexpected archive response (%1).").arg(pe.errorString()));
        return;
    }
    mergeDaily(root.value(QStringLiteral("daily")).toObject(), QDate());
    fetchRecentDays();
}

// Fill the ~5-day gap between the archive and today using the forecast API.
void WeatherWindow::fetchRecentDays()
{
    statusBar()->showMessage(tr("Fetching recent days for %1 ...").arg(m_cityName));
    const City &c = kCities[m_cityIndex];
    QUrlQuery q;
    q.addQueryItem(QStringLiteral("latitude"),  QString::number(c.lat, 'f', 4));
    q.addQueryItem(QStringLiteral("longitude"), QString::number(c.lon, 'f', 4));
    q.addQueryItem(QStringLiteral("daily"), QStringLiteral(
        "temperature_2m_max,temperature_2m_min,temperature_2m_mean"));
    q.addQueryItem(QStringLiteral("timezone"), QStringLiteral("auto"));
    q.addQueryItem(QStringLiteral("past_days"), QStringLiteral("14"));
    q.addQueryItem(QStringLiteral("forecast_days"), QStringLiteral("1"));
    QUrl url(QStringLiteral("https://api.open-meteo.com/v1/forecast"));
    url.setQuery(q);
    QNetworkReply *reply = m_net->get(QNetworkRequest(url));
    connect(reply, &QNetworkReply::finished, this, [this, reply] { onRecentFinished(reply); });
}

void WeatherWindow::onRecentFinished(QNetworkReply *reply)
{
    reply->deleteLater();
    if (reply->error() == QNetworkReply::NoError) {
        const QJsonDocument doc = QJsonDocument::fromJson(reply->readAll());
        mergeDaily(doc.object().value(QStringLiteral("daily")).toObject(), QDate::currentDate());
    }
    finalize();
}

void WeatherWindow::mergeDaily(const QJsonObject &daily, const QDate &maxDate)
{
    const QJsonArray times = daily.value(QStringLiteral("time")).toArray();
    const QJsonArray hi = daily.value(QStringLiteral("temperature_2m_max")).toArray();
    const QJsonArray lo = daily.value(QStringLiteral("temperature_2m_min")).toArray();
    const QJsonArray mn = daily.value(QStringLiteral("temperature_2m_mean")).toArray();
    const int n = qMin(times.size(), qMin(hi.size(), qMin(lo.size(), mn.size())));
    for (int i = 0; i < n; ++i) {
        const QDate d = QDate::fromString(times.at(i).toString(), QStringLiteral("yyyy-MM-dd"));
        if (!d.isValid()) continue;
        if (maxDate.isValid() && d > maxDate) continue;
        if (hi.at(i).isNull() || lo.at(i).isNull() || mn.at(i).isNull()) continue;
        DayRec rec;
        rec.date  = d;
        rec.tmax  = hi.at(i).toDouble();
        rec.tmin  = lo.at(i).toDouble();
        rec.tmean = mn.at(i).toDouble();
        m_merged.insert(d, rec);   // QMap keeps it sorted
    }
}

void WeatherWindow::fail(const QString &msg)
{
    if (!m_merged.isEmpty()) { finalize(msg); return; }   // keep partial data
    m_loading = false;
    m_loadBtn->setEnabled(true);
    statusBar()->showMessage(msg, 10000);
    updateChart();
    updatePanel();
    QMessageBox::warning(this, tr("Could not load data"),
        msg + tr("\n\nCheck your internet connection. (Linux: Qt needs OpenSSL for HTTPS.)"));
}

void WeatherWindow::finalize(const QString &warning)
{
    m_loading = false;
    m_loadBtn->setEnabled(true);
    m_data = m_merged.values().toVector();
    if (m_data.isEmpty()) { fail(tr("No usable data returned.")); return; }
    computeClimatology();
    computeForecasts(7);
    updateChart();
    updatePanel();
    statusBar()->showMessage(tr("Loaded %1 days for %2%3")
        .arg(m_data.size()).arg(m_cityName)
        .arg(warning.isEmpty() ? QString() : QStringLiteral(" (warning: %1)").arg(warning)), 8000);
}

// ------------------------- math -------------------------

void WeatherWindow::computeClimatology()
{
    std::vector<double> sumM(367, 0.0), sumHi(367, 0.0), sumLo(367, 0.0);
    std::vector<int>    cnt(367, 0);
    for (const DayRec &r : m_data) {
        const int d = r.date.dayOfYear();
        ++cnt[d];
        sumM[d]  += r.tmean;
        sumHi[d] += r.tmax - r.tmean;
        sumLo[d] += r.tmean - r.tmin;
    }
    std::vector<double> rawM(367, 0.0), rawHi(367, 0.0), rawLo(367, 0.0);
    std::vector<int>    rawCnt(367, 0);
    for (int d = 1; d <= 366; ++d) {
        if (cnt[d] > 0) {
            rawM[d] = sumM[d] / cnt[d]; rawHi[d] = sumHi[d] / cnt[d]; rawLo[d] = sumLo[d] / cnt[d];
            rawCnt[d] = cnt[d];
        }
    }
    auto nearest = [&](int d) {                       // fill gaps from nearest populated day
        for (int k = 1; k < 200; ++k) {
            if (rawCnt[wrapDoy(d - k)] > 0) return wrapDoy(d - k);
            if (rawCnt[wrapDoy(d + k)] > 0) return wrapDoy(d + k);
        }
        return d;
    };
    for (int d = 1; d <= 366; ++d)
        if (rawCnt[d] == 0) {
            const int s = nearest(d);
            rawM[d] = rawM[s]; rawHi[d] = rawHi[s]; rawLo[d] = rawLo[s]; rawCnt[d] = 1;
        }
    m_climMean.fill(0.0, 367);
    m_climHi.fill(0.0, 367);
    m_climLo.fill(0.0, 367);
    for (int d = 1; d <= 366; ++d) {                  // smooth with +/-3 day window
        double sm = 0, sh = 0, sl = 0; int n = 0;
        for (int k = -3; k <= 3; ++k) {
            const int dd = wrapDoy(d + k);
            if (rawCnt[dd] > 0) { sm += rawM[dd]; sh += rawHi[dd]; sl += rawLo[dd]; ++n; }
        }
        if (n > 0) { m_climMean[d] = sm / n; m_climHi[d] = sh / n; m_climLo[d] = sl / n; }
    }
}

void WeatherWindow::computeForecasts(int n)
{
    m_forecasts.clear();
    if (m_data.isEmpty()) return;
    const int tailN = qMin(7, m_data.size());         // recent anomaly vs. normal
    double anom = 0;
    for (int i = m_data.size() - tailN; i < m_data.size(); ++i)
        anom += m_data.at(i).tmean - m_climMean.at(m_data.at(i).date.dayOfYear());
    anom /= tailN;
    m_recentAnomaly = anom;
    QDate d = m_data.last().date;
    for (int k = 1; k <= n; ++k) {
        d = d.addDays(1);
        const int doy = d.dayOfYear();
        Forecast f;
        f.date     = d;
        f.histMean = m_climMean.at(doy);
        f.tmean    = m_climMean.at(doy) + anom * std::pow(0.8, k);
        f.tmax     = f.tmean + m_climHi.at(doy);
        f.tmin     = f.tmean - m_climLo.at(doy);
        m_forecasts.append(f);
    }
}

// ------------------------- chart -------------------------

void WeatherWindow::clearChart()
{
    const QList<QAbstractSeries *> seriesList = m_chart->series();
    for (QAbstractSeries *s : seriesList) { m_chart->removeSeries(s); s->deleteLater(); }
    const QList<QAbstractAxis *> axisList = m_chart->axes();
    for (QAbstractAxis *a : axisList) { m_chart->removeAxis(a); a->deleteLater(); }
}

void WeatherWindow::updateChart()
{
    clearChart();
    if (m_data.isEmpty()) { m_chart->setTitle(tr("No data - choose a city and click Load")); return; }
    const bool timeline = m_viewBox->currentIndex() == 0;
    if (timeline) buildTimelineChart(); else buildOverlayChart();
    m_chart->setTitle(QStringLiteral("%1 - daily temperatures %2-%3%4")
        .arg(m_cityName)
        .arg(m_data.first().date.year())
        .arg(m_data.last().date.year())
        .arg(timeline ? QString() : tr("  (year overlay of daily means)")));
    m_chart->legend()->setVisible(true);
    m_chart->legend()->setAlignment(Qt::AlignBottom);
}

void WeatherWindow::buildTimelineChart()
{
    double yMin = 1e9, yMax = -1e9;
    auto consider = [&](double v) { yMin = qMin(yMin, v); yMax = qMax(yMax, v); };
    for (const DayRec &r : m_data)     { consider(r.tmax); consider(r.tmin); }
    for (const Forecast &f : m_forecasts) { consider(f.tmax); consider(f.tmin); }

    struct Spec { QCheckBox *box; QString name; QColor color; };
    const Spec specs[3] = {
        { m_chkMax,  tr("Daily high"), QColor(214, 69, 65)  },
        { m_chkMin,  tr("Daily low"),  QColor(52, 120, 246) },
        { m_chkMean, tr("Daily mean"), QColor(46, 170, 80)  },
    };
    QLineSeries *series[3] = { nullptr, nullptr, nullptr };
    for (int i = 0; i < 3; ++i) {
        if (!specs[i].box->isChecked()) continue;
        QLineSeries *s = new QLineSeries;
        s->setName(specs[i].name);
        s->setColor(specs[i].color);
        QPen pen = s->pen(); pen.setWidth(1); s->setPen(pen);
        for (const DayRec &r : m_data)
            s->append(toMs(r.date), i == 0 ? r.tmax : (i == 1 ? r.tmin : r.tmean));
        m_chart->addSeries(s);
        series[i] = s;
    }

    // Forecast: dashed mean line + translucent band between predicted high/low
    QLineSeries *upper = nullptr, *lower = nullptr, *meanFs = nullptr;
    QAreaSeries *band = nullptr;
    if (!m_forecasts.isEmpty()) {
        const DayRec &last = m_data.last();
        upper = new QLineSeries;  lower = new QLineSeries;
        meanFs = new QLineSeries; meanFs->setName(tr("Forecast mean"));
        upper->append(toMs(last.date), last.tmax);
        lower->append(toMs(last.date), last.tmin);
        meanFs->append(toMs(last.date), last.tmean);
        for (const Forecast &f : m_forecasts) {
            upper->append(toMs(f.date), f.tmax);
            lower->append(toMs(f.date), f.tmin);
            meanFs->append(toMs(f.date), f.tmean);
        }
        band = new QAreaSeries(upper, lower);
        band->setName(tr("Forecast range"));
        band->setBrush(QColor(230, 126, 34, 60));
        band->setPen(QPen(QColor(230, 126, 34, 140), 1));
        if (!upper->parent()) upper->setParent(band);   // ensure cleanup
        if (!lower->parent()) lower->setParent(band);
        QPen dash(QColor(211, 84, 0), 2);
        dash.setStyle(Qt::DashLine);
        meanFs->setPen(dash);
        m_chart->addSeries(band);
        m_chart->addSeries(meanFs);
    }

    QDateTimeAxis *xAxis = new QDateTimeAxis;
    xAxis->setTitleText(tr("Date"));
    const qint64 spanDays = m_data.first().date.daysTo(m_data.last().date);
    xAxis->setFormat(spanDays > 800 ? QStringLiteral("MMM yyyy") : QStringLiteral("MMM d, yyyy"));
    xAxis->setTickCount(spanDays > 800 ? 8 : 6);
    QValueAxis *yAxis = new QValueAxis;
    yAxis->setTitleText(tr("Temperature (%1)").arg(kDeg));
    yAxis->setLabelFormat(QStringLiteral("%.0f"));
    yAxis->setRange(std::floor(yMin) - 2.0, std::ceil(yMax) + 2.0);
    m_chart->addAxis(xAxis, Qt::AlignBottom);
    m_chart->addAxis(yAxis, Qt::AlignLeft);

    for (int i = 0; i < 3; ++i)
        if (series[i]) { series[i]->attachAxis(xAxis); series[i]->attachAxis(yAxis); }
    if (band) {
        upper->attachAxis(xAxis);  upper->attachAxis(yAxis);
        lower->attachAxis(xAxis);  lower->attachAxis(yAxis);
        band->attachAxis(xAxis);   band->attachAxis(yAxis);
        meanFs->attachAxis(xAxis); meanFs->attachAxis(yAxis);
    }
    xAxis->setMin(QDateTime(m_data.first().date, QTime(0, 0)));
    const QDate xEnd = m_forecasts.isEmpty() ? m_data.last().date : m_forecasts.last().date;
    xAxis->setMax(QDateTime(xEnd, QTime(23, 0)));
}

void WeatherWindow::buildOverlayChart()
{
    double yMin = 1e9, yMax = -1e9;
    QMap<int, QLineSeries *> byYear;
    for (const DayRec &r : m_data) {
        yMin = qMin(yMin, r.tmean); yMax = qMax(yMax, r.tmean);
        QLineSeries *s = byYear.value(r.date.year());
        if (!s) {
            s = new QLineSeries;
            s->setName(QString::number(r.date.year()));
            byYear.insert(r.date.year(), s);
            m_chart->addSeries(s);
        }
        s->append(r.date.dayOfYear(), r.tmean);
    }
    const QList<int> years = byYear.keys();
    for (int i = 0; i < years.size(); ++i)
        byYear.value(years.at(i))->setColor(QColor::fromHsvF(std::fmod(0.62 * i, 1.0), 0.75, 0.85));

    QLineSeries *normal = new QLineSeries;            // multi-year normal
    normal->setName(tr("Normal (avg of years)"));
    normal->setColor(QColor(40, 40, 40));
    QPen p = normal->pen(); p.setWidth(3); normal->setPen(p);
    for (int doy = 1; doy <= 366; ++doy) normal->append(doy, m_climMean.at(doy));
    m_chart->addSeries(normal);

    if (!m_forecasts.isEmpty()) {
        QScatterSeries *fs = new QScatterSeries;
        fs->setName(tr("Forecast (next days)"));
        fs->setMarkerSize(9);
        fs->setColor(QColor(230, 126, 34));
        for (const Forecast &f : m_forecasts) {
            fs->append(f.date.dayOfYear(), f.tmean);
            yMin = qMin(yMin, f.tmin); yMax = qMax(yMax, f.tmax);
        }
        m_chart->addSeries(fs);
    }

    QCategoryAxis *xAxis = new QCategoryAxis;
    xAxis->setRange(1, 366);
    xAxis->setTitleText(tr("Day of year"));
    for (int m = 1; m <= 12; ++m) {
        const QDate d(2000, m, 1);                    // leap reference so day 366 fits
        xAxis->append(d.toString(QStringLiteral("MMM")), d.dayOfYear());
    }
    xAxis->setLabelsPosition(QCategoryAxis::AxisLabelsPositionOnValue);
    QValueAxis *yAxis = new QValueAxis;
    yAxis->setTitleText(tr("Daily mean (%1)").arg(kDeg));
    yAxis->setLabelFormat(QStringLiteral("%.0f"));
    yAxis->setRange(std::floor(yMin) - 2.0, std::ceil(yMax) + 2.0);
    m_chart->addAxis(xAxis, Qt::AlignBottom);
    m_chart->addAxis(yAxis, Qt::AlignLeft);
    for (QAbstractSeries *s : m_chart->series()) { s->attachAxis(xAxis); s->attachAxis(yAxis); }
}

// ------------------------- panel -------------------------

void WeatherWindow::updatePanel()
{
    if (m_data.isEmpty()) {
        m_info->setText(tr("No data loaded."));
        m_table->setRowCount(0);
        m_hist->clear();
        return;
    }
    const DayRec &last = m_data.last();
    m_info->setText(tr(
        "<b>%1</b> &mdash; %2 days: %3 &rarr; %4<br>"
        "Last data point %5: mean %6%10 (high %7%10, low %8%10)<br>"
        "Recent anomaly vs. normal: <b>%9%10</b>")
        .arg(m_cityName, QString::number(m_data.size()),
             m_data.first().date.toString(Qt::ISODate), m_data.last().date.toString(Qt::ISODate),
             last.date.toString(Qt::ISODate))
        .arg(QString::number(last.tmean, 'f', 1), QString::number(last.tmax, 'f', 1),
             QString::number(last.tmin, 'f', 1))
        .arg((m_recentAnomaly >= 0 ? QStringLiteral("+") : QString()) + QString::number(m_recentAnomaly, 'f', 1))
        .arg(kDeg));

    m_table->setRowCount(m_forecasts.size());
    for (int k = 0; k < m_forecasts.size(); ++k) {
        const Forecast &f = m_forecasts.at(k);
        m_table->setItem(k, 0, new QTableWidgetItem(f.date.toString(QStringLiteral("ddd MMM d yyyy"))));
        m_table->setItem(k, 1, numItem(f.tmax));
        m_table->setItem(k, 2, numItem(f.tmin));
        m_table->setItem(k, 3, numItem(f.tmean));
        m_table->setItem(k, 4, numItem(f.histMean));
        if (k == 0) for (int c = 0; c < 5; ++c) {
            QFont fo = m_table->item(k, c)->font(); fo.setBold(true);
            m_table->item(k, c)->setFont(fo);
        }
    }
    if (!m_forecasts.isEmpty()) m_hist->setHtml(historyText(m_forecasts.first().date));
}

QString WeatherWindow::historyText(const QDate &d) const
{
    const int doy = d.dayOfYear();
    double meanSum = 0; int n = 0;
    double coldest = 1e9, warmest = -1e9; int coldYear = 0, warmYear = 0;
    for (const DayRec &r : m_data) {
        if (r.date.dayOfYear() != doy) continue;
        ++n; meanSum += r.tmean;
        if (r.tmin < coldest) { coldest = r.tmin; coldYear = r.date.year(); }
        if (r.tmax > warmest) { warmest = r.tmax; warmYear = r.date.year(); }
    }
    if (!n) return QString();
    return tr("<b>%1 in history (%2 yr):</b><br>avg mean %3%9 &nbsp; coldest %4%9 (%5) &nbsp; warmest %6%9 (%7)")
        .arg(d.toString(QStringLiteral("MMM d")), QString::number(n))
        .arg(QString::number(meanSum / n, 'f', 1))
        .arg(QString::number(coldest, 'f', 1), QString::number(coldYear))
        .arg(QString::number(warmest, 'f', 1), QString::number(warmYear))
        .arg(kDeg);
}

void WeatherWindow::exportCsv()
{
    if (m_data.isEmpty()) return;
    const QString fn = QFileDialog::getSaveFileName(this, tr("Export CSV"),
        m_cityName.toLower().replace(' ', '_') + QStringLiteral("_daily_temps.csv"),
        tr("CSV files (*.csv)"));
    if (fn.isEmpty()) return;
    QFile file(fn);
    if (!file.open(QIODevice::WriteOnly | QIODevice::Text)) {
        QMessageBox::warning(this, tr("Export failed"), tr("Could not write to %1").arg(fn));
        return;
    }
    QTextStream ts(&file);
    ts << "date,tmax_c,tmin_c,tmean_c\n";
    for (const DayRec &r : m_data)
        ts << r.date.toString(Qt::ISODate) << ',' << QString::number(r.tmax, 'f', 2) << ','
           << QString::number(r.tmin, 'f', 2) << ',' << QString::number(r.tmean, 'f', 2) << '\n';
    statusBar()->showMessage(tr("Exported %1 rows to %2").arg(m_data.size()).arg(fn), 6000);
}

int main(int argc, char *argv[])
{
    QApplication::setAttribute(Qt::AA_EnableHighDpiScaling);
    QApplication app(argc, argv);
    QApplication::setApplicationName(QStringLiteral("Canada Temperature Explorer"));
    WeatherWindow w;
    w.show();
    return app.exec();
}
