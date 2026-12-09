#ifndef EDITROOM_QT_LANGUAGE_HPP
#define EDITROOM_QT_LANGUAGE_HPP

#include <QObject>
#include <QTranslator>

class UiLanguage final : public QObject {
    Q_OBJECT
    Q_PROPERTY(QString language READ language WRITE setLanguage NOTIFY languageChanged FINAL)
    Q_PROPERTY(bool restartRequired READ restartRequired NOTIFY languageChanged FINAL)
public:
    explicit UiLanguage(QObject *parent = nullptr);
    QString language() const { return m_language; }
    bool restartRequired() const { return m_language != m_loaded; }
    void setLanguage(const QString &language);
Q_SIGNALS:
    void languageChanged();
private:
    QString m_language, m_loaded;
    QTranslator m_translator, m_qtTranslator, m_quickTranslator;
};

#endif
