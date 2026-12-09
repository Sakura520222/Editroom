#include "core.hpp"

#include <QDebug>
#include <QObject>

QString externalFailure(const QString &diagnostic, const QString &summary)
{
    if (!diagnostic.isEmpty())
        qWarning().noquote() << "Editroom diagnostic:" << diagnostic;
    return summary;
}

QString coreFailure(const GError *error, const QString &summary)
{
    if (!error)
        return summary;
    qWarning().noquote() << "Editroom core diagnostic:" << g_quark_to_string(error->domain)
                         << error->code << QString::fromUtf8(error->message);
    QString reason;
    if (error->domain == G_IO_ERROR) {
        switch (error->code) {
        case G_IO_ERROR_NOT_FOUND:
            reason = QObject::tr("The file or resource could not be found."); break;
        case G_IO_ERROR_PERMISSION_DENIED:
            reason = QObject::tr("Access was denied. Check file permissions."); break;
        case G_IO_ERROR_NO_SPACE:
            reason = QObject::tr("There is not enough free disk space."); break;
        case G_IO_ERROR_INVALID_ARGUMENT:
            reason = QObject::tr("The values are invalid or conflict with the current edit."); break;
        case G_IO_ERROR_NOT_SUPPORTED:
            reason = QObject::tr("This operation or media format is not supported."); break;
        case G_IO_ERROR_BUSY:
            reason = QObject::tr("The file or resource is currently in use."); break;
        case G_IO_ERROR_CANCELLED:
            reason = QObject::tr("The operation was cancelled."); break;
        case G_IO_ERROR_TIMED_OUT:
            reason = QObject::tr("The operation timed out."); break;
        default: break;
        }
    }
    return reason.isEmpty() ? summary : QObject::tr("%1 %2").arg(summary, reason);
}
