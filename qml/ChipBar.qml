import QtQuick

// A row of filter chips: [{ key, label }, ...]. Give it a width: long translations and narrow windows wrap the
// chips onto further lines instead of letting them run under the Now Playing panel.
Flow {
    id: bar

    property var chips: []
    property string current
    signal picked(string key)

    spacing: 8

    Repeater {
        model: bar.chips
        Chip {
            required property var modelData
            text: modelData.label
            active: modelData.key === bar.current
            onClicked: bar.picked(modelData.key)
        }
    }
}
