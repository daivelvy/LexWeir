import QtQuick
import QtQuick.Controls
import QtQuick.Layouts

Rectangle {
    id: topbar
    color: Theme.bgSidebar

    property bool trayPopoverOpen: false
    signal toggleTrayPopoverRequested()

    readonly property var trafficVmRef: studio ? studio.traffic : null
    readonly property var trayRef: (typeof trayPulse !== "undefined" && trayPulse) ? trayPulse : null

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
        spacing: 8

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
            implicitWidth: statusRow.implicitWidth + 18
            color: {
                if (!studio || !studio.connected) return Theme.amberSoft
                if (studio.killSwitchActive) return Theme.redSoft
                if (studio.auditOnly) return Theme.amberSoft
                return Theme.bgSurface
            }
            border.color: {
                if (!studio || !studio.connected) return Theme.amberBorder
                if (studio.killSwitchActive) return Theme.redBorder
                if (studio.auditOnly) return Theme.amberBorder
                return Theme.border
            }

            RowLayout {
                id: statusRow
                anchors.centerIn: parent
                spacing: 6

                Rectangle {
                    width: 8
                    height: 8
                    radius: 4
                    color: {
                        if (!studio || !studio.connected) return Theme.amber
                        if (studio.killSwitchActive) return Theme.red
                        if (studio.auditOnly) return Theme.amber
                        return Theme.green
                    }
                }

                Text {
                    font.pixelSize: 11
                    color: {
                        if (!studio || !studio.connected) return Theme.amber
                        if (studio.killSwitchActive) return Theme.red
                        if (studio.auditOnly) return Theme.amber
                        return Theme.textSecondary
                    }
                    text: {
                        if (!studio || !studio.connected) {
                            return "Disconnected · rev #" + (studio ? studio.activeRev : 0)
                        }
                        if (studio.killSwitchActive) {
                            return "Killed (Fail-Closed · 503)"
                        }
                        var prefix = studio.auditOnly ? "Audit-Only" : "Running"
                        return prefix + " · " + studio.listenHost + ":" + studio.listenPort + " · rev #" + studio.activeRev
                    }
                }
            }
        }

        // Engineering Micro-Badge: p99 overhead · 0-heap
        Rectangle {
            visible: topbar.width >= 1180
            radius: 12
            implicitHeight: 24
            implicitWidth: perfText.implicitWidth + 14
            color: "#1434d399"
            border.color: "#4034d399"

            Text {
                id: perfText
                anchors.centerIn: parent
                text: "⚡ p99 " + (trafficVmRef ? trafficVmRef.p99LatencyText : "0.14ms") + " · 0-heap"
                color: Theme.green
                font.family: Theme.fontMono
                font.pixelSize: 11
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
                        font.pixelSize: 11
                        font.weight: (studio && !studio.enterpriseMode) ? Font.DemiBold : Font.Normal
                        color: (studio && !studio.enterpriseMode) ? Theme.textPrimary : Theme.textSecondary
                        horizontalAlignment: Text.AlignHCenter
                        verticalAlignment: Text.AlignVCenter
                    }
                    background: Rectangle {
                        radius: 6
                        implicitHeight: 24
                        implicitWidth: 104
                        color: (studio && !studio.enterpriseMode) ? Theme.bgSurface2 : "transparent"
                    }
                }

                Button {
                    text: "🔒 Enterprise · Managed"
                    onClicked: studio.switchMode("enterprise")
                    contentItem: Text {
                        text: parent.text
                        font.pixelSize: 11
                        font.weight: (studio && studio.enterpriseMode) ? Font.DemiBold : Font.Normal
                        color: (studio && studio.enterpriseMode) ? Theme.indigoText : Theme.textSecondary
                        horizontalAlignment: Text.AlignHCenter
                        verticalAlignment: Text.AlignVCenter
                    }
                    background: Rectangle {
                        radius: 6
                        implicitHeight: 24
                        implicitWidth: 150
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
                    text: "草稿 (" + (studio ? studio.dirtyCount : 0) + ")"
                    color: Theme.amber
                    font.pixelSize: 11
                    font.weight: Font.Medium
                }

                Button {
                    text: "放弃"
                    onClicked: studio.discardChanges()
                    contentItem: Text {
                        text: parent.text
                        color: Theme.textSecondary
                        font.pixelSize: 11
                        horizontalAlignment: Text.AlignHCenter
                        verticalAlignment: Text.AlignVCenter
                    }
                    background: Rectangle {
                        radius: 5
                        implicitHeight: 22
                        implicitWidth: 40
                        color: parent.hovered ? Theme.bgSurface2 : "transparent"
                    }
                }

                Button {
                    text: "校验并应用"
                    onClicked: studio.validateAndApplyChanges()
                    contentItem: Text {
                        text: parent.text
                        color: "#091124"
                        font.pixelSize: 11
                        font.weight: Font.DemiBold
                        horizontalAlignment: Text.AlignHCenter
                        verticalAlignment: Text.AlignVCenter
                    }
                    background: Rectangle {
                        radius: 5
                        implicitHeight: 22
                        implicitWidth: 78
                        color: parent.hovered ? "#739eff" : Theme.accent
                    }
                }
            }
        }

        // System Tray Pulse Popover Trigger
        Button {
            id: trayBtn
            onClicked: topbar.toggleTrayPopoverRequested()
            contentItem: RowLayout {
                spacing: 5
                Rectangle {
                    width: 8
                    height: 8
                    radius: 4
                    color: trayRef ? trayRef.pulseColorHex : Theme.green
                }
                Text {
                    text: "托盘微件"
                    color: topbar.trayPopoverOpen ? Theme.accentText : Theme.textPrimary
                    font.pixelSize: 11
                    font.weight: Font.Medium
                    verticalAlignment: Text.AlignVCenter
                }
            }
            background: Rectangle {
                radius: 6
                implicitHeight: 28
                implicitWidth: 84
                color: topbar.trayPopoverOpen
                       ? Theme.accentSoft
                       : (parent.hovered ? Theme.bgHover : Theme.bgSurface2)
                border.color: topbar.trayPopoverOpen ? Theme.accent : Theme.borderStrong
            }
        }

        // Kill Switch Emergency Button (1-second Fail-Closed; never blocked by traffic loading)
        Button {
            text: (studio && studio.killSwitchActive) ? "⏻ 已断流 (恢复)" : "⏻ Kill Switch"
            onClicked: studio.toggleKillSwitch()
            contentItem: Text {
                text: parent.text
                color: (studio && studio.killSwitchActive) ? "#ffffff" : Theme.red
                font.pixelSize: 11
                font.weight: (studio && studio.killSwitchActive) ? Font.DemiBold : Font.Medium
                horizontalAlignment: Text.AlignHCenter
                verticalAlignment: Text.AlignVCenter
            }
            background: Rectangle {
                radius: 6
                implicitHeight: 28
                implicitWidth: (studio && studio.killSwitchActive) ? 116 : 98
                color: (studio && studio.killSwitchActive)
                       ? Theme.redSolid
                       : (parent.hovered ? "#3df87171" : Theme.redSoft)
                border.color: (studio && studio.killSwitchActive) ? "#ef4444" : Theme.redBorder
            }
        }
    }
}
