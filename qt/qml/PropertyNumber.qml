import QtQuick
import QtQuick.Controls
import QtQuick.Layouts

TextField {
    id: field
    property real minimum: 0
    property real maximum: 10000
    property int decimals: 3
    property bool edited: false
    readonly property var numberLocale: Qt.locale()
    readonly property real number: {
        try {
            return Number.fromLocaleString(numberLocale, text)
        } catch (_) {
            return NaN
        }
    }
    Layout.fillWidth: true
    selectByMouse: true
    inputMethodHints: Qt.ImhFormattedNumbersOnly
    validator: DoubleValidator {
        bottom: field.minimum
        top: field.maximum
        decimals: field.decimals
        locale: field.numberLocale.name
        notation: DoubleValidator.StandardNotation
    }
    onTextEdited: edited = true

    function load(value) {
        text = Number(value ?? 0).toLocaleString(numberLocale, 'f', decimals)
        edited = false
    }
}
