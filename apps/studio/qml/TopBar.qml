import QtQuick
import QtQuick.Controls
import QtQuick.Layouts

Rectangle {
    id: topbar
    color: Theme.bgSidebar

    Rectangle {
        anchors.left: parent.left
        anchors.right: parent.right
        anchors.bottom: parent.bottom
        height: 1
        color: Theme.border
    }

    RowLayout {
        anchors.fill: parent
        anchors.leftMargin: 14
        anchors.rightMargin: 14
        spacing: 10

        // Brand Mark
        RowLayout {
            spacing: 7
            Rectangle {
                width: 22
                height: 22
                radius: 5
                gradient: Gradient {
                    orientation: Gradient.Horizontal
                    GradientStop { position: 0.0; color: Theme.accent }
                    GradientStop { position: 1.0; color: Theme.green }
                }
                Text {
                    anchors.centerIn: parent
                    text: "LW"
                    color: "#0b101d"
                    font.pixelSize: 10
                    font.weight: Font.ExtraBold
                }
            }
            Text {
                text: "LexWeir Studio"
                color: Theme.textPrimary
                font.pixelSize: 13
                font.weight: Font.DemiBold
            }
        }

        // Gateway Live Status Pill + rev #N
        Rectangle {
            radius: 14
            implicitHeight: 28
            implicitWidth: statusRow.implicitWidth + 20
            color: {
                if (!studio || !studio.connected) return Theme.amberSoft
                if (studio.killSwitchActive) return Theme.redSoft
                return Theme.bgSurface
            }
            border.color: {
                if (!studio || !studio.connected) return Theme.amberBorder
                if (studio.killSwitchActive) return Theme.redBorder
                return Theme.border
            }

            RowLayout {
                id: statusRow
                anchors.centerIn: parent
                spacing: 7

                Rectangle {
                    width: 8
                    height: 8
                    radius: 4
                    color: {
                        if (!studio || !studio.connected) return Theme.amber
                        if (studio.killSwitchActive) return Theme.red
                        return Theme.green
                    }
                }

                Text {
                    font.pixelSize: 12
                    color: {
                        if (!studio || !studio.connected) return Theme.amber
                        if (studio.killSwitchActive) return Theme.red
                        return Theme.textSecondary
                    }
                    text: {
                        if (!studio || !studio.connected) {
                            return "Disconnected · rev #" + (studio ? studio.activeRev : 0)
                        }
                        if (studio.killSwitchActive) {
                            return "Killed (Fail-Closed · 503)"
                        }
                        return "Running · " + studio.listenHost + ":" + studio.listenPort + " · rev #" + studio.activeRev
                    }
                }
            }
        }

        // Personal Local / Enterprise Managed Mode Switcher
        Rectangle {
            radius: 8
            color: Theme.bgInput
            border.color: Theme.border
            implicitHeight: 30
            implicitWidth: modeRow.implicitWidth + 6

            RowLayout {
                id: modeRow
                anchors.centerIn: parent
                spacing: 2

                Button {
                    text: "Personal · Local"
                    onClicked: studio.switchMode("personal")
                    contentItem: Text {
                        text: parent.text
                        font.pixelSize: 12
                        font.weight: (studio && !studio.enterpriseMode) ? Font.DemiBold : Font.Normal
                        color: (studio && !studio.enterpriseMode) ? Theme.textPrimary : Theme.textSecondary
                        horizontalAlignment: Text.AlignHCenter
                        verticalAlignment: Text.AlignVCenter
                    }
                    background: Rectangle {
                        radius: 6
                        implicitHeight: 24
                        implicitWidth: 112
                        color: (studio && !studio.enterpriseMode) ? Theme.bgSurface2 : "transparent"
                    }
                }

                Button {
                    text: "🔒 Enterprise · Managed"
                    onClicked: studio.switchMode("enterprise")
                    contentItem: Text {
                        text: parent.text
                        font.pixelSize: 12
                        font.weight: (studio && studio.enterpriseMode) ? Font.DemiBold : Font.Normal
                        color: (studio && studio.enterpriseMode) ? Theme.indigoText : Theme.textSecondary
                        horizontalAlignment: Text.AlignHCenter
                        verticalAlignment: Text.AlignVCenter
                    }
                    background: Rectangle {
                        radius: 6
                        implicitHeight: 24
                        implicitWidth: 158
                        color: (studio && studio.enterpriseMode) ? Theme.indigoSoft : "transparent"
                        border.color: (studio && studio.enterpriseMode) ? Theme.indigoBorder : "transparent"
                    }
                }
            }
        }

        Item { Layout.fillWidth: true }

        // Dirty Draft Pill (Discard / Validate & Apply SIGHUP)
        Rectangle {
            visible: studio && studio.hasDirtyChanges
            radius: 8
            color: Theme.amberSoft
            border.color: Theme.amberBorder
            implicitHeight: 30
            implicitWidth: dirtyRow.implicitWidth + 14

            RowLayout {
                id: dirtyRow
                anchors.centerIn: parent
                spacing: 6

                Text {
                    text: "未发布草稿 (" + (studio ? studio.dirtyCount : 0) + ")"
                    color: Theme.amber
                    font.pixelSize: 12
                    font.weight: Font.Medium
                }

                Button {
                    text: "放弃"
                    onClicked: studio.discardChanges()
                    contentItem: Text {
                        text: parent.text
                        color: Theme.textSecondary
                        font.pixelSize: 12
                        horizontalAlignment: Text.AlignHCenter
                        verticalAlignment: Text.AlignVCenter
                    }
                    background: Rectangle {
                        radius: 5
                        implicitHeight: 22
                        implicitWidth: 44
                        color: parent.hovered ? Theme.bgSurface2 : "transparent"
                    }
                }

                Button {
                    text: "校验并应用 (SIGHUP)"
                    onClicked: studio.validateAndApplyChanges()
                    contentItem: Text {
                        text: parent.text
                        color: "#091124"
                        font.pixelSize: 12
                        font.weight: Font.DemiBold
                        horizontalAlignment: Text.AlignHCenter
                        verticalAlignment: Text.AlignVCenter
                    }
                    background: Rectangle {
                        radius: 5
                        implicitHeight: 22
                        implicitWidth: 132
                        color: parent.hovered ? "#739eff" : Theme.accent
                    }
                }
            }
        }

        // Real-time Data Source Badge: LIVE · UDS vs MOCK · DEMO
        Rectangle {
            id: dataSourceBadge
            objectName: "dataSourceBadge"
            radius: 12
            implicitHeight: 26
            implicitWidth: dataSourceRow.implicitWidth + 16
            color: (studio && !studio.usingMockBackend) ? Theme.greenSoft : Theme.amberSoft
            border.color: (studio && !studio.usingMockBackend) ? Theme.greenBorder : Theme.amberBorder

            RowLayout {
                id: dataSourceRow
                anchors.centerIn: parent
                spacing: 6

                Rectangle {
                    width: 7
                    height: 7
                    radius: 3.5
                    color: (studio && !studio.usingMockBackend) ? Theme.green : Theme.amber
                }

                Text {
                    objectName: "dataSourceBadgeText"
                    text: studio ? studio.dataSourceBadgeText : "MOCK · DEMO"
                    color: (studio && !studio.usingMockBackend) ? Theme.green : Theme.amber
                    font.pixelSize: 11
                    font.weight: Font.Bold
                }
            }
        }

        // Kill Switch Emergency Button
        Button {
            text: (studio && studio.killSwitchActive) ? "⏻ 已断流 (点击恢复)" : "⏻ Kill Switch"
            onClicked: studio.toggleKillSwitch()
            contentItem: Text {
                text: parent.text
                color: (studio && studio.killSwitchActive) ? "#ffffff" : Theme.red
                font.pixelSize: 12
                font.weight: (studio && studio.killSwitchActive) ? Font.DemiBold : Font.Medium
                horizontalAlignment: Text.AlignHCenter
                verticalAlignment: Text.AlignVCenter
            }
            background: Rectangle {
                radius: 6
                implicitHeight: 28
                implicitWidth: (studio && studio.killSwitchActive) ? 136 : 104
                color: (studio && studio.killSwitchActive)
                       ? Theme.redSolid
                       : (parent.hovered ? "#3df87171" : Theme.redSoft)
                border.color: (studio && studio.killSwitchActive) ? "#ef4444" : Theme.redBorder
            }
        }
    }
}
