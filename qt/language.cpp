#include "language.hpp"

#include <QCoreApplication>
#include <QLibraryInfo>
#include <QLocale>
#include <QSettings>

UiLanguage::UiLanguage(QObject *parent) : QObject(parent)
{
    QSettings settings;
    m_language = qEnvironmentVariable("EDITROOM_LANGUAGE", settings.value(QStringLiteral("interface/language")).toString());
    if (m_language != QStringLiteral("zh_CN") && m_language != QStringLiteral("en_US"))
        m_language = QLocale::system().language() == QLocale::Chinese ? QStringLiteral("zh_CN") : QStringLiteral("en_US");
    m_loaded = m_language;
    QLocale::setDefault(QLocale(m_loaded));
    const QString catalog = QStringLiteral("editroom_%1").arg(m_loaded);
    if (m_translator.load(catalog, QCoreApplication::applicationDirPath() + QStringLiteral("/translations")) ||
        m_translator.load(QStringLiteral(":/i18n/%1.qm").arg(catalog)))
        QCoreApplication::installTranslator(&m_translator);
    if (m_qtTranslator.load(QStringLiteral("qtbase_%1").arg(m_loaded),
                            QCoreApplication::applicationDirPath() + QStringLiteral("/translations")) ||
        m_qtTranslator.load(QStringLiteral("qtbase_%1").arg(m_loaded),
                            QLibraryInfo::path(QLibraryInfo::TranslationsPath)))
        QCoreApplication::installTranslator(&m_qtTranslator);
    if (m_quickTranslator.load(QStringLiteral("qtdeclarative_%1").arg(m_loaded),
                               QCoreApplication::applicationDirPath() + QStringLiteral("/translations")) ||
        m_quickTranslator.load(QStringLiteral("qtdeclarative_%1").arg(m_loaded),
                               QLibraryInfo::path(QLibraryInfo::TranslationsPath)))
        QCoreApplication::installTranslator(&m_quickTranslator);
}

void UiLanguage::setLanguage(const QString &language)
{
    if ((language != QStringLiteral("zh_CN") && language != QStringLiteral("en_US")) || m_language == language)
        return;
    QSettings settings;
    settings.setValue(QStringLiteral("interface/language"), language);
    m_language = language;
    Q_EMIT languageChanged();
}
