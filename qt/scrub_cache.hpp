#ifndef EDITROOM_QT_SCRUB_CACHE_HPP
#define EDITROOM_QT_SCRUB_CACHE_HPP

#include <QObject>
#include <QStringList>
#include <memory>

class QtScrubCache final : public QObject {
    Q_OBJECT

public:
    static constexpr qint64 defaultCapacity = 6'000'000'000LL;

    // The optional directory is dedicated to proxy data. All public calls belong to the owner thread.
    explicit QtScrubCache(const QString &directory = {}, QObject *parent = nullptr,
                          qint64 capacity = defaultCapacity);
    ~QtScrubCache() override;

    // Returns the available proxy, or queues background work and lets the caller use the original.
    QString request(const QString &source);
    void retainSources(const QStringList &sources);
    void invalidate(const QString &source);
    void setPlaybackActive(bool active);
    void clear();

    // Preview workers can recheck a selected proxy immediately before using it.
    static bool matchesSource(const QString &source, const QString &proxy);

Q_SIGNALS:
    void ready(const QString &source, const QString &proxy);
    void invalidated(const QString &source);

private:
    struct State;
    std::unique_ptr<State> m_state;

    void enqueue(const QString &key);
    void startNext();
    void finishJob();
    void checkSources();
    void finishCheck();
};

#endif
