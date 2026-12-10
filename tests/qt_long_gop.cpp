// Stage 4: generated H.264/HEVC, independent sequential FFmpeg oracle,
// public Qt scrub path and timestamped MLT playback. Never a hardware-sync claim.
#include "editor.hpp"
#include "preview.hpp"
#include "scrub_cache.hpp"
#include "qt_mcp_client.hpp"
extern "C" {
#include "scrub_audio.h"
}
#include <QDir>
#include <QFileInfo>
#include <QGuiApplication>
#include <QJsonDocument>
#include <QSaveFile>
#include <QSettings>
#include <QtEndian>
#include <QQuickView>
#include <QQuickItem>
#include <QQmlContext>
#include <QQmlComponent>
#include <QSGRendererInterface>
#include <atomic>
#include <algorithm>
#include <cmath>
#include <vector>
#ifdef Q_OS_WIN
#include <windows.h>
#include <psapi.h>
#endif

using namespace Qt::StringLiterals;
using McpTest::waitFor;
#define CHECK(x) do { if (!(x)) { qCritical() << "Stage4" << __LINE__ << #x; return false; } } while (false)
namespace {
bool run(const QString &program, const QStringList &args, QByteArray *output = nullptr)
{
    QProcess process;
    process.start(program, args);
    const bool ok = process.waitForStarted() && process.waitForFinished(300000)
        && process.exitStatus() == QProcess::NormalExit && process.exitCode() == 0;
    if (output) *output = process.readAllStandardOutput();
    if (!ok) qCritical().noquote() << program << process.errorString() << process.readAllStandardError();
    if (process.state() != QProcess::NotRunning) { process.kill(); process.waitForFinished(); }
    return ok;
}
QJsonObject summary(std::vector<double> values)
{
    if (values.empty()) return {};
    std::sort(values.begin(), values.end());
    return {{"samples", int(values.size())}, {"p50Ms", values[values.size()/2]},
        {"p95Ms", values[size_t(std::ceil(values.size()*0.95))-1]}, {"maxMs", values.back()}};
}
QJsonObject memory()
{
#ifdef Q_OS_WIN
    PROCESS_MEMORY_COUNTERS_EX counters{}; counters.cb=sizeof(counters);
    if(GetProcessMemoryInfo(GetCurrentProcess(),reinterpret_cast<PROCESS_MEMORY_COUNTERS *>(&counters),sizeof(counters)))
        return {{"workingSetMiB",double(counters.WorkingSetSize)/(1024*1024)},
            {"peakWorkingSetMiB",double(counters.PeakWorkingSetSize)/(1024*1024)},
            {"privateMiB",double(counters.PrivateUsage)/(1024*1024)}};
#endif
    return {{"available",false}};
}
// Optional native upload/presentation probe. This is not an audio/display loopback.
class Presentation {
public:
    Presentation(EditorController &editor, const std::shared_ptr<PreviewStore> &store)
        : preview(store)
    {
        if (!qEnvironmentVariableIsSet("ER_LONG_GOP_NATIVE")) return;
        view=std::make_unique<QQuickView>();
        view->engine()->addImageProvider("preview",new PreviewProvider(store));
        view->rootContext()->setContextProperty("editor",&editor);
        QQmlComponent component(view->engine());
        component.setData(R"(
            import QtQuick
            Rectangle {
                width: 1040; height: 660; color: "#151515"
                Image {
                    objectName: "probeImage"
                    anchors.fill: parent; anchors.margins: 32
                    source: editor.previewSource; cache: false; asynchronous: false
                    fillMode: Image.PreserveAspectFit
                }
            })",QUrl("inline:stage4.qml"));
        if (!waitFor([&]{return component.status()!=QQmlComponent::Loading;},10000) || !component.isReady())
            qFatal("Native preview QML failed: %s",qPrintable(component.errorString()));
        view->setContent(QUrl(),&component,component.create());
        view->setTitle("Editroom Stage 4 native preview");
        view->resize(1040,660);
        QObject::connect(&editor,&EditorController::previewChanged,view.get(),[this,&editor] {
            const QMutexLocker lock(&mutex);
            currentTime=editor.time(); ++serial;
        });
        QObject::connect(view.get(),&QQuickWindow::beforeSynchronizing,view.get(),[this] {
            const QMutexLocker lock(&mutex);
            synchronizedSerial=serial; synchronizedTime=currentTime;
        },Qt::DirectConnection);
        QObject::connect(view.get(),&QQuickWindow::frameSwapped,view.get(),[this] {
            const QMutexLocker lock(&mutex);
            if (!recording || synchronizedSerial==lastSerial) return;
            lastSerial=synchronizedSerial;
            if (frames++) gaps.push_back((clock.nsecsElapsed()-lastWall)/1e6);
            else {firstWall=clock.nsecsElapsed();firstTime=synchronizedTime;}
            lastWall=clock.nsecsElapsed();lastTime=synchronizedTime;
        },Qt::DirectConnection);
        view->show();
        if (!waitFor([this]{return view->isExposed();},10000))
            qFatal("Native preview window was not exposed");
        picture=view->rootObject()->findChild<QQuickItem *>("probeImage");
        if (!picture) qFatal("Native preview image item is missing");
    }
    void start()
    {
        if (!view) return;
        const QMutexLocker lock(&mutex);
        recording=false; frames=0; gaps.clear(); lastSerial=serial;clock.start(); recording=true;
    }
    QJsonObject stop()
    {
        if (!view) return {{"measured",false}};
        recording=false;
        // grabWindow waits for render completion before reading collected data.
        const auto image=view->grabWindow();
        const double paintedWidth=picture->property("paintedWidth").toDouble();
        const double paintedHeight=picture->property("paintedHeight").toDouble();
        const auto corner=picture->mapToScene(QPointF((picture->width()-paintedWidth)/2,
                                                     (picture->height()-paintedHeight)/2));
        const double dpr=view->devicePixelRatio();
        const QRect area(qRound(corner.x()*dpr),qRound(corner.y()*dpr),
                         qRound(paintedWidth*dpr),qRound(paintedHeight*dpr));
        const auto actual=image.copy(area).scaled(160,90).convertToFormat(QImage::Format_RGB888);
        const auto expected=preview->frame().scaled(160,90).convertToFormat(QImage::Format_RGB888);
        double error=0;
        if (picture->property("status").toInt()!=1 || actual.isNull() || expected.isNull())
            qFatal("Native preview image was not ready for readback");
        for(int y=0;y<90;++y)
            for(int x=0;x<160*3;++x)
                error+=std::abs(int(actual.constScanLine(y)[x])-int(expected.constScanLine(y)[x]));
        error/=160*90*3;
        if(error>22) qFatal("Native preview readback does not match the delivered image: MAE %.3f",error);
        const QMutexLocker lock(&mutex);
        if (frames<2) qFatal("Native preview did not present distinct playback frames");
        return {{"measured",true},{"platform",QGuiApplication::platformName()},
            {"visible",view->isVisible()},{"exposed",view->isExposed()},
            {"graphicsApi",int(view->rendererInterface()->graphicsApi())},
            {"frames",frames},{"distinctFps",(frames-1)*1e9/std::max(1.0,double(lastWall-firstWall))},
            {"timelineRate",(lastTime-firstTime)*1e9/std::max(1.0,double(lastWall-firstWall))},
            {"gaps",summary(gaps)},{"readbackSize",image.width()},{"readbackMae",error},
            {"scope","native QQuickView preview image + frameSwapped, not full editor or physical scanout/audio latency"}};
    }
    ~Presentation() { if (view) {recording=false;view->hide();view.reset();} }
private:
    std::unique_ptr<QQuickView> view;
    std::shared_ptr<PreviewStore> preview;
    QQuickItem *picture=nullptr;
    QElapsedTimer clock;
    QMutex mutex;
    std::atomic_bool recording=false;
    quint64 serial=0,synchronizedSerial=0,lastSerial=0;
    double currentTime=0,synchronizedTime=0,firstTime=0,lastTime=0;
    qint64 firstWall=0,lastWall=0;
    int frames=0;
    std::vector<double> gaps;
};
// Barcode is inside the decoded picture, not read from the container timestamp.
int identity(const QImage &image)
{
    if (image.isNull()) return -1;
    int id = 0;
    for (int bit = 0; bit < 9; ++bit) {
        const auto color = image.pixelColor(int(image.width()*(bit+0.5)/9), image.height()/8);
        const int gray = qGray(color.rgb());
        if (gray > 70 && gray < 180) return -1;
        if (gray >= 180) id |= 1 << bit;
    }
    return id;
}
struct Oracle {
    QByteArray bytes;
    int count = 0;
    QImage frame(int at) const {
        if (at < 0 || at >= count) return {};
        return QImage(reinterpret_cast<const uchar *>(bytes.constData()+at*160*90*3),
                      160, 90, 160*3, QImage::Format_RGB888);
    }
};
bool matches(const QImage &image, const Oracle &oracle, int at)
{
    if (identity(image) != at || identity(oracle.frame(at)) != at) {
        qCritical() << "Frame identity: asked / actual / oracle" << at << identity(image) << identity(oracle.frame(at));
        return false;
    }
    const auto actual = image.scaled(160, 90, Qt::IgnoreAspectRatio, Qt::SmoothTransformation).convertToFormat(QImage::Format_RGB888);
    const auto expected = oracle.frame(at);
    double error = 0;
    for (int y=0; y<90; ++y)
        for (int x=0; x<160*3; ++x)
            error += std::abs(int(actual.constScanLine(y)[x])-int(expected.constScanLine(y)[x]));
    error /= 160*90*3;
    if (error > 22) qCritical() << "Decoded picture MAE" << error << "frame" << at;
    return error <= 22;
}
bool inspect(const QString &probe, const QString &source, const QString &codec, int fps, QJsonObject &details)
{
    QByteArray output;
    CHECK(run(probe, {"-v", "error", "-show_streams", "-show_frames", "-of", "json", source}, &output));
    const auto root = QJsonDocument::fromJson(output).object();
    const auto streams = root["streams"].toArray();
    CHECK(streams.size() == (codec == "hevc" ? 3 : 2));
    CHECK(streams[0].toObject()["codec_name"] == codec);
    int bframes=0, frames=0, prior=0, maxGop=0;
    for (const auto &value : root["frames"].toArray()) {
        const auto frame=value.toObject();
        if (frame["media_type"] != "video") continue;
        CHECK(std::abs(frame["best_effort_timestamp_time"].toString().toDouble()-frames/double(fps)) < 1e-5);
        if (frame["key_frame"].toInt()) { maxGop=std::max(maxGop, frames-prior); prior=frames; }
        if (frame["pict_type"] == "B") ++bframes;
        ++frames;
    }
    maxGop=std::max(maxGop, frames-prior);
    CHECK(frames == int(4.5*fps) && bframes > 0 && maxGop >= 60 && maxGop <= 250);
    details={{"codec", codec}, {"frames", frames}, {"maxGop", maxGop}, {"bFrames", bframes},
        {"sourceAudioStreams", streams.size()-1}, {"width", streams[0].toObject()["width"]},
        {"height", streams[0].toObject()["height"]}, {"fps", fps}};
    return true;
}
// Detect the first 0.5-second cue in the actual timeline mix; no encoded export.
bool syncContent(const ErProject *project, QJsonObject &details, double cue=0.5)
{
    std::shared_ptr<GBytes> pcm(er_scrub_audio_render(project, nullptr, nullptr), g_bytes_unref);
    CHECK(pcm);
    gsize size=0;
    const auto *data=static_cast<const char *>(g_bytes_get_data(pcm.get(), &size));
    constexpr int rate=ER_SCRUB_AUDIO_RATE;
    const int samples=int(size/4);
    int onset=-1;
    for (int i=int((cue-0.10)*rate); i<int((cue+0.10)*rate) && i<samples; ++i)
        if (std::abs(int(qFromLittleEndian<qint16>(data+i*4))) > 2000) { onset=i; break; }
    CHECK(onset>=0);
    Media graph(er_media_new(project, nullptr));
    CHECK(graph);
    int video=-1;
    for (int i=int((cue-0.10)*project->fps); i<=int((cue+0.10)*project->fps); ++i) {
        int w=0,h=0;
        GBytes *pixels=er_media_seek(graph.get(), i/project->fps, 320, 180, &w, &h, nullptr);
        auto image=rgbaPreviewImage(pixels,w,h);
        CHECK(!image.isNull());
        if (qGray(image.pixelColor(image.width()/8,image.height()*5/8).rgb())>180) { video=i; break; }
    }
    CHECK(video>=0);
    const double delta=onset/double(rate)-video/project->fps;
    details={{"audioOnsetSeconds", onset/double(rate)}, {"videoOnsetSeconds", video/project->fps},
        {"audioMinusVideoMs", delta*1000}, {"limitMs", 500/project->fps},
        {"scope", "decoded timeline content, not physical device latency"}};
    CHECK(std::abs(delta)<=0.5/project->fps);
    return true;
}
bool allCues(const ErProject *project,QJsonObject &details)
{
    QJsonArray cues;double maximum=0;
    for(double time:{0.5,1.5,2.5,3.5}) {
        QJsonObject cue;CHECK(syncContent(project,cue,time));
        maximum=std::max(maximum,std::abs(cue["audioMinusVideoMs"].toDouble()));cues.append(cue);
    }
    details={{"cues",cues},{"maxAbsAvMs",maximum}};
    return true;
}
bool verify(const QString &ffmpeg, const QString &cmake, const QString &script,
            const QDir &out, const QString &codec, bool uhd, QJsonObject &report)
{
    const int fps=uhd ? 60 : 30;
    const QString source=out.filePath(u"中文 长GOP-%1-%2.mp4"_s.arg(codec, uhd ? "4k60" : "sd"));
    if (!qEnvironmentVariableIsSet("ER_LONG_GOP_REUSE_FIXTURES"))
        CHECK(run(cmake, {"-DFFMPEG="+ffmpeg, "-DOUTPUT="+source, "-DCODEC="+codec,
            uhd ? "-DUHD=ON" : "-DUHD=OFF", "-P", script}));
    const auto probe=QDir(QFileInfo(ffmpeg).absolutePath()).filePath(
#ifdef Q_OS_WIN
        "ffprobe.exe"
#else
        "ffprobe"
#endif
    );
    CHECK(inspect(probe,source,codec,fps,report));
    report["fixtureBytes"]=QFileInfo(source).size();
    report["memoryBeforeImport"]=memory();
    Oracle oracle;
    CHECK(run(ffmpeg,{"-v","error","-i",source,"-map","0:v:0","-an","-vf","scale=160:90:flags=bilinear",
        "-pix_fmt","rgb24","-fps_mode","passthrough","-f","rawvideo","-"}, &oracle.bytes));
    oracle.count=int(oracle.bytes.size()/(160*90*3));
    CHECK(oracle.count==int(fps*4.5));
    EditorServices services;
    services.scrubCache=std::make_shared<QtScrubCache>(out.filePath("cache-"+codec));
    auto store=std::make_shared<PreviewStore>();
    EditorController editor(store,nullptr,services);
    Presentation presentation(editor,store);
    CHECK(editor.setSequenceProfile(uhd?3840:640,uhd?2160:360,fps,false));
    bool proxyReady=false;
    QObject::connect(services.scrubCache.get(), &QtScrubCache::ready, &editor,
        [&](const QString &,const QString &) { proxyReady=true; });
    QElapsedTimer timer; timer.start();
    editor.importMedia({QUrl::fromLocalFile(source)});
    CHECK(waitFor([&]{return !editor.importing() && editor.assets().size()==1;},30000));
    report["importMs"]=timer.nsecsElapsed()/1e6;
    editor.selectAsset(editor.assets().first().toMap()["id"].toString());
    editor.placeSelected();
    CHECK(waitFor([&]{return !store->frame().isNull();},30000));
    CHECK(editor.fps()==fps && editor.frameWidth()==(uhd?3840:640));
    report["importToFirstFrameMs"]=timer.nsecsElapsed()/1e6;
    CHECK(waitFor([&]{return proxyReady;},120000));
    report["importToProxyMs"]=timer.nsecsElapsed()/1e6;
    report["memoryAfterProxy"]=memory();
    const int positions[]={17,83,31,117,61,4,102,44,128,59,91,13};
    for (bool proxy : {false,true}) {
        std::vector<double> timings;
        for(int at:positions) {
            if(uhd) at*=2;
            const auto prior=editor.previewSource(); timer.restart();
            if(proxy) editor.scrubTo(at/double(fps)); else editor.seek(at/double(fps));
            CHECK(waitFor([&]{return editor.previewSource()!=prior && editor.previewIsProxy()==proxy;},30000));
            timings.push_back(timer.nsecsElapsed()/1e6);
            CHECK(matches(store->frame(),oracle,at));
        }
        report[proxy?"proxyScrub":"originalSeek"]=summary(timings);
    }
    int deliveries=0, wrong=0;
    const auto observer=QObject::connect(&editor,&EditorController::previewChanged,&editor,[&]{
        if(!editor.previewIsProxy()) return;
        ++deliveries;
        // During a burst Qt may deliver an older requested frame, but never an invalid picture.
        const int id=identity(store->frame());
        if(id<0 || id>=oracle.count || !matches(store->frame(),oracle,id)) ++wrong;
    });
    for(int i=0;i<60;++i) {
        editor.scrubTo((1+(i*37)%(oracle.count-2))/double(fps));
        QCoreApplication::processEvents(QEventLoop::AllEvents,5);
        QThread::msleep(8);
    }
    const int finalAt=uhd?179:89;
    editor.scrubTo(finalAt/double(fps));
    const auto prior=editor.previewSource(); timer.restart(); editor.finishScrub();
    CHECK(waitFor([&]{return editor.previewSource()!=prior && !editor.previewIsProxy();},30000));
    QObject::disconnect(observer);
    CHECK(deliveries>=2 && wrong==0 && matches(store->frame(),oracle,finalAt));
    report["burst"] = QJsonObject{{"requests",61},{"proxyDeliveries",deliveries},{"wrongPictures",wrong},
        {"releaseExactMs",timer.nsecsElapsed()/1e6}};
    std::vector<double> releases;
    for(int repeat=0;repeat<20;++repeat) {
        const int at=1+(repeat*37+17)%(oracle.count-2);
        auto old=editor.previewSource();editor.scrubTo(at/double(fps));
        CHECK(waitFor([&]{return old!=editor.previewSource() && editor.previewIsProxy();},30000));
        CHECK(matches(store->frame(),oracle,at));
        old=editor.previewSource();timer.restart();editor.finishScrub();
        CHECK(waitFor([&]{return old!=editor.previewSource() && !editor.previewIsProxy();},30000));
        releases.push_back(timer.nsecsElapsed()/1e6);
        CHECK(matches(store->frame(),oracle,at));
    }
    report["releaseExact"]=summary(releases);
    editor.setPlaybackProxiesEnabled(false);
    for(bool proxy:{false,true}) {
        editor.setPlaybackProxiesEnabled(proxy);
        editor.seek(0.25);
        const auto old=editor.previewSource();
        CHECK(waitFor([&]{return editor.previewSource()!=old && !editor.previewIsProxy();}));
        int shown=0,bad=0; double first=-1,last=-1,firstWall=0,lastWall=0;
        std::vector<double> gaps;int priorFrame=-1,dropped=0;
        const auto connection=QObject::connect(&editor,&EditorController::previewChanged,&editor,[&]{
            if(!editor.playing() || store->frame().isNull()) return;
            const double wall=timer.nsecsElapsed()/1e6;
            const int at=int(std::lround(editor.time()*fps));
            if(priorFrame>=0) dropped+=std::max(0,at-priorFrame-1);
            priorFrame=at;
            if(!matches(store->frame(),oracle,at)) ++bad;
            if(first<0) {first=editor.time();firstWall=wall;}
            if(shown) gaps.push_back(wall-lastWall);
            last=editor.time();lastWall=wall;++shown;
        });
        presentation.start();timer.restart();editor.togglePlayback();
        const bool ended=waitFor([&]{return !editor.playing();},60000);
        QObject::disconnect(connection);
        CHECK(ended && shown>5 && bad==0);
        report[proxy?"proxyPlayback":"originalPlayback"]=QJsonObject{{"frames",shown},{"badFrames",bad},
            {"deliveredFps",(shown-1)*1000/std::max(1.0,lastWall-firstWall)},
            {"timelineRate",(last-first)*1000/std::max(1.0,lastWall-firstWall)},
            {"wallMs",timer.nsecsElapsed()/1e6},{"presentationGaps",summary(gaps)}, {"memory",memory()},
            {"previewWidth",store->frame().width()},{"physicalOutputMeasured",false},
            {"skippedTimelineFrames",dropped},{"nativePresentation",presentation.stop()}};
    }
    const auto path=out.filePath(codec+".room");
    CHECK(editor.saveProject(QUrl::fromLocalFile(path)));
    Project project(er_project_load(path.toUtf8().constData(),nullptr));
    CHECK(project);
    QJsonObject sync;
    CHECK(allCues(project.get(),sync)); report["uneditedSync"]=sync;
    // Repeat the decoded sync assertion after a linked split and head/tail trim.
    const auto *clip=static_cast<const ErClip *>(project->clips->pdata[0]);
    const QByteArray id(clip->id);
    CHECK(er_project_split(project.get(),id.constData(),2,nullptr));
    CHECK(er_project_trim(project.get(),id.constData(),0.1,1.9,nullptr));
    CHECK(allCues(project.get(),sync)); report["editedSync"]=sync;
    return true;
}
bool dual(const QDir &out, bool uhd, QJsonObject &report)
{
    const int fps=uhd?60:30;
    Project project(er_project_new());
    project->width=uhd?3840:640;project->height=uhd?2160:360;project->fps=fps;
    QStringList ids;
    for(int lane=0;lane<2;++lane) {
        const QString codec=lane?"hevc":"h264";
        const QString source=out.filePath(u"中文 长GOP-%1-%2.mp4"_s.arg(codec,uhd?"4k60":"sd"));
        Asset imported(er_media_probe(source.toUtf8().constData(),nullptr));CHECK(imported);
        const auto *asset=er_project_add_asset(project.get(),imported.get(),nullptr);CHECK(asset);
        const auto *v=static_cast<const ErTrack *>(project->video_tracks->pdata[lane]);
        const auto *a=static_cast<const ErTrack *>(project->audio_tracks->pdata[lane]);
        const auto *clip=er_project_place(project.get(),asset->id,v->id,a->id,0,nullptr);CHECK(clip);
        ids.append(QString::fromUtf8(clip->id));
        auto transform=er_clip_transform_default();transform.scale=0.5;transform.x=lane?0.25:-0.25;
        CHECK(er_project_set_transform(project.get(),clip->id,&transform,nullptr));
    }
    // Two simultaneous video tracks + two simultaneous audio tracks, not two source streams.
    CHECK(project->clips->len==4);
    QJsonArray stages;
    for(bool edited:{false,true}) {
        if(edited) for(const auto &id:ids) {
            CHECK(er_project_split(project.get(),id.toUtf8().constData(),2,nullptr));
            CHECK(er_project_trim(project.get(),id.toUtf8().constData(),0.1,1.9,nullptr));
        }
        QJsonArray syncs;
        // Isolate each lane's real decoded audio/video for half-frame cue measurements.
        // Combined mix is separately checked against these two isolated PCM renders.
        std::array<QByteArray,2> pcm;
        for(int lane=0;lane<2;++lane) {
            Project isolated(er_project_copy(project.get()));
            for(int other=0;other<2;++other) {
                static_cast<ErTrack *>(isolated->video_tracks->pdata[other])->hidden=other!=lane;
                static_cast<ErTrack *>(isolated->audio_tracks->pdata[other])->muted=other!=lane;
            }
            for(guint i=0;i<isolated->clips->len;++i) {
                auto *clip=static_cast<ErClip *>(isolated->clips->pdata[i]);
                if(er_project_track(isolated.get(),clip->track_id)->kind==ER_VIDEO) clip->has_transform=FALSE;
            }
            QJsonObject sync;CHECK(allCues(isolated.get(),sync));syncs.append(sync);
            std::shared_ptr<GBytes> audio(er_scrub_audio_render(isolated.get(),nullptr,nullptr),g_bytes_unref);CHECK(audio);
            gsize size=0;const char *data=static_cast<const char *>(g_bytes_get_data(audio.get(),&size));
            pcm[lane]=QByteArray(data,qsizetype(size));
        }
        std::shared_ptr<GBytes> audio(er_scrub_audio_render(project.get(),nullptr,nullptr),g_bytes_unref);CHECK(audio);
        gsize size=0;const char *data=static_cast<const char *>(g_bytes_get_data(audio.get(),&size));
        CHECK(size==gsize(pcm[0].size()) && pcm[0].size()==pcm[1].size());
        double mixError=0;
        for(qsizetype i=0;i<qsizetype(size);i+=2) {
            const int sum=int(qFromLittleEndian<qint16>(pcm[0].constData()+i))+int(qFromLittleEndian<qint16>(pcm[1].constData()+i));
            mixError=std::max(mixError,double(std::abs(int(qFromLittleEndian<qint16>(data+i))-sum)));
        }
        CHECK(mixError<=4);
        const auto path=out.filePath(edited?"dual-edited.room":"dual.room");
        CHECK(er_project_save(project.get(),path.toUtf8().constData(),nullptr));
        EditorServices services;
        services.scrubCache=std::make_shared<QtScrubCache>(out.filePath("cache-dual"));
        auto store=std::make_shared<PreviewStore>();EditorController editor(store,nullptr,services);
        Presentation presentation(editor,store);
        editor.setPlaybackProxiesEnabled(false);CHECK(editor.openProject(QUrl::fromLocalFile(path)));
        CHECK(waitFor([&]{return !store->frame().isNull();},30000));
        CHECK(waitFor([&]{
            for(guint i=0;i<project->assets->len;++i)
                if(services.scrubCache->request(QString::fromUtf8(static_cast<ErAsset *>(project->assets->pdata[i])->path)).isEmpty())
                    return false;
            return true;
        },120000));
        const auto valid=[&](const QImage &image,int at) {
            const int y=image.height()/4,h=image.height()/2;
            return !image.isNull() && identity(image.copy(0,y,image.width()/2,h))==at
                && identity(image.copy(image.width()/2,y,image.width()/2,h))==at;
        };
        for(int at:{17,49,23,53}) {
            if(uhd) at*=2;
            auto old=editor.previewSource();editor.seek(at/double(fps));
            CHECK(waitFor([&]{return old!=editor.previewSource();},30000));
            CHECK(valid(store->frame(),at));
        }
        for(bool proxy:{false,true}) {
            editor.setPlaybackProxiesEnabled(proxy);
            int shown=0,bad=0,proxyShown=0,priorFrame=-1,dropped=0;
            double first=-1,last=0,fw=0,lw=0;QElapsedTimer timer;std::vector<double> gaps;
            editor.seek(0.25);auto old=editor.previewSource();CHECK(waitFor([&]{return old!=editor.previewSource();},30000));
            const auto connection=QObject::connect(&editor,&EditorController::previewChanged,&editor,[&]{
                if(!editor.playing()) return;
                const int at=int(std::lround(editor.time()*fps));
                if(priorFrame>=0) dropped+=std::max(0,at-priorFrame-1);
                priorFrame=at;
                // Ignore the deliberate trim gap (1.9..2); visible layers must match.
                if(!(edited && editor.time()>=1.9 && editor.time()<2) && !valid(store->frame(),at)) ++bad;
                const double wall=timer.nsecsElapsed()/1e6;
                if(first<0){first=editor.time();fw=wall;}else gaps.push_back(wall-lw);
                last=editor.time();lw=wall;++shown;
                proxyShown+=editor.previewIsProxy();
            });
            presentation.start();timer.start();editor.togglePlayback();
            const bool ended=waitFor([&]{return !editor.playing();},60000);
            QObject::disconnect(connection);CHECK(ended && shown>5 && bad==0);
            CHECK(proxyShown==((proxy && uhd)?shown:0));
            stages.append(QJsonObject{{"edited",edited},{"proxy",proxy},{"proxyFrames",proxyShown},
                {"laneSync",syncs},{"mixMaxSampleError",mixError},
                {"shown",shown},{"badPictures",bad},{"deliveredFps",(shown-1)*1000/std::max(1.0,lw-fw)},
                {"timelineRate",(last-first)*1000/std::max(1.0,lw-fw)},
                {"skippedTimelineFrames",dropped},{"presentationGaps",summary(gaps)},
                {"nativePresentation",presentation.stop()}});
        }
    }
    report={{"stages",stages},{"runtimePhysicalAvSyncMeasured",false}};
    return true;
}
}
int main(int argc,char **argv)
{
    QGuiApplication app(argc,argv);
    if(argc!=6) return 2;
    const QDir out(QString::fromLocal8Bit(argv[4]));
    if(!QDir().mkpath(out.absolutePath())) return 2;
    QSettings::setDefaultFormat(QSettings::IniFormat);
    QSettings::setPath(QSettings::IniFormat,QSettings::UserScope,out.filePath("settings"));
    QCoreApplication::setOrganizationName("EditroomStage4");QCoreApplication::setApplicationName("LongGop");
    QJsonObject root{{"uhd",QString::fromLocal8Bit(argv[5])=="uhd"}, {"platform",QSysInfo::prettyProductName()},
        {"qt",QT_VERSION_STR}, {"audioDriver",QString::fromUtf8(qgetenv("SDL_AUDIODRIVER"))}};
    bool ok=true;
    for(const auto &codec:{u"h264"_s,u"hevc"_s}) {
        QJsonObject result;
        const bool passed=verify(QString::fromLocal8Bit(argv[1]),QString::fromLocal8Bit(argv[2]),
            QString::fromLocal8Bit(argv[3]),out,codec,root["uhd"].toBool(),result);
        result["passed"]=passed;root[codec]=result;ok &= passed;
        if(!passed) break;
    }
    if(ok) {QJsonObject result;ok=dual(out,root["uhd"].toBool(),result);result["passed"]=ok;root["dualTrack"]=result;}
    QSaveFile report(out.filePath("metrics.json"));
    if(!report.open(QIODevice::WriteOnly)) return 2;
    report.write(QJsonDocument(root).toJson());if(!report.commit()) return 2;
    qInfo().noquote()<<QJsonDocument(root).toJson(QJsonDocument::Compact);
    return ok?0:1;
}
