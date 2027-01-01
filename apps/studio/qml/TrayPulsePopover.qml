import QtQuick
import QtQuick.Controls
import QtQuick.Layouts

Rectangle {
    id: popover
    width: 316
    implicitHeight: popCol.implicitHeight
    radius: 12
    color: "#161a26"
    border.color: Theme.borderStrong

    signal closeRequested()

    readonly property var trayRef: (typeof trayPulse !== "undefined" && trayPulse) ? trayPulse : null
    readonly property var sparkData: trayRef ? trayRef.throughputSparkline : [24, 48, 35, 62, 85, 44, 52, 92, 66, 38, 74, 58]

    ColumnLayout {
        id: popCol
        anchors.left: parent.left
        anchors.right: parent.right
        spacing: 0

        // Header
        Rectangle {
            Layout.fillWidth: true
            Layout.preferredHeight: 38
            radius: 12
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
                anchors.leftMargin: 12
                anchors.rightMargin: 8
                spacing: 7

                Rectangle {
                    width: 9
                    height: 9
                    radius: 5
                    color: trayRef ? trayRef.pulseColorHex : Theme.green
                }

                Text {
                    text: "LexWeir 系统托盘脉搏灯"
                    color: Theme.textPrimary
                    font.pixelSize: 12
                    font.weight: Font.DemiBold
                    Layout.fillWidth: true
                }

                Button {
                    text: "✕"
                    onClicked: popover.closeRequested()
                    contentItem: Text {
                        text: parent.text
                        color: Theme.textSecondary
                        font.pixelSize: 11
                        horizontalAlignment: Text.AlignHCenter
                        verticalAlignment: Text.AlignVCenter
                    }
                    background: Rectangle {
                        radius: 4
                        implicitWidth: 22
                        implicitHeight: 22
                        color: parent.hovered ? Theme.bgSurface2 : "transparent"
                    }
                }
            }
        }

        // Body
        ColumnLayout {
            Layout.fillWidth: true
            Layout.margins: 12
            spacing: 9

            RowLayout {
                Layout.fillWidth: true
                Text {
                    text: "当前活跃信任域"
                    color: Theme.textSecondary
                    font.pixelSize: 11
                    Layout.fillWidth: true
                }
                Rectangle {
                    readonly property string tier: trayRef ? trayRef.activeTrustTier : "enterprise_zdr"
                    radius: 5
                    color: Theme.tierBg(tier)
                    border.color: Theme.tierBorder(tier)
                    implicitWidth: tierPillLbl.implicitWidth + 12
                    implicitHeight: 20
                    Text {
                        id: tierPillLbl
                        anchors.centerIn: parent
                        text: trayRef ? (trayRef.activeTierCode + " · " + trayRef.activeTierName) : "Tier 1 · 企业 ZDR"
                        color: Theme.tierFg(parent.tier)
                        font.pixelSize: 11
                        font.weight: Font.DemiBold
                    }
                }
            }

            // Throughput Sparkline Card
            Rectangle {
                Layout.fillWidth: true
                radius: 7
                color: Theme.bgInput
                border.color: Theme.border
                implicitHeight: 54

                ColumnLayout {
                    anchors.fill: parent
                    anchors.margins: 8
                    spacing: 4

                    RowLayout {
                        Layout.fillWidth: true
                        Text {
                            text: "实时吞吐脉搏"
                            color: Theme.textMuted
                            font.pixelSize: 11
                            Layout.fillWidth: true
                        }
                        Text {
                            text: "⚡ " + (trayRef ? trayRef.p99LatencyText : "0.14ms") + " p99"
                            color: Theme.green
                            font.family: Theme.fontMono
                            font.pixelSize: 11
                        }
                    }

                    RowLayout {
                        Layout.fillWidth: true
                        Layout.preferredHeight: 22
                        spacing: 3
                        Repeater {
                            model: popover.sparkData
                            delegate: Item {
                                required property var modelData
                                Layout.fillWidth: true
                                Layout.fillHeight: true
                                Rectangle {
                                    anchors.left: parent.left
                                    anchors.right: parent.right
                                    anchors.bottom: parent.bottom
                                    height: Math.max(3, Math.round(parent.height * Math.min(100, Number(modelData)) / 100.0))
                                    radius: 2
                                    color: trayRef ? trayRef.pulseColorHex : Theme.accent
                                    opacity: 0.85
                                }
                            }
                        }
                    }
                }
            }

            // Recent Block Summary (click jumps to the blocked trace)
            Rectangle {
                Layout.fillWidth: true
                radius: 7
                color: Theme.redSoft
                border.color: Theme.redBorder
                implicitHeight: blkBoxCol.implicitHeight + 14

                ColumnLayout {
                    id: blkBoxCol
                    anchors.fill: parent
                    anchors.margins: 7
                    spacing: 2
                    Text {
                        text: "🛡️ 最近拦截 (" + (trayRef ? trayRef.latestBlockTime : "无") + ")"
                        color: Theme.redTextLight
                        font.pixelSize: 11
                        font.weight: Font.DemiBold
                    }
                    Text {
                        text: trayRef ? trayRef.latestBlockSummary : "暂无拦截记录"
                        color: Theme.redTextLight
                        font.family: Theme.fontMono
                        font.pixelSize: 11
                        elide: Text.ElideRight
                        Layout.fillWidth: true
                    }
                }

                MouseArea {
                    anchors.fill: parent
                    cursorShape: Qt.PointingHandCursor
                    onClicked: {
                        if (trayRef) trayRef.openLatestBlockedTrace()
                        popover.closeRequested()
                    }
                }
            }

            // 1-second Quick Actions: Audit-Only (Enterprise-locked) & Kill Switch
            RowLayout {
                Layout.fillWidth: true
                spacing: 6

                Button {
                    Layout.fillWidth: true
                    enabled: trayRef ? trayRef.auditOnlyActionEnabled : false
                    text: trayRef ? trayRef.auditOnlyActionLabel : "Audit-Only 15m"
                    ToolTip.visible: hovered && Boolean(trayRef && trayRef.auditOnlyDisabledReason.length > 0)
                    ToolTip.text: trayRef ? trayRef.auditOnlyDisabledReason : ""
                    onClicked: if (trayRef) trayRef.triggerAuditOnlyToggle()

                    contentItem: Text {
                        text: parent.text
                        font.pixelSize: 11
                        font.weight: Font.Medium
                        opacity: parent.enabled ? 1.0 : 0.45
                        color: (studio && studio.auditOnly) ? Theme.amber : Theme.textPrimary
                        horizontalAlignment: Text.AlignHCenter
                        verticalAlignment: Text.AlignVCenter
                        elide: Text.ElideRight
                    }
                    background: Rectangle {
                        radius: 6
                        implicitHeight: 28
                        color: (studio && studio.auditOnly) ? Theme.amberSoft : (parent.hovered ? Theme.bgHover : Theme.bgSurface2)
                        border.color: (studio && studio.auditOnly) ? Theme.amberBorder : Theme.borderStrong
                    }
                }

                Button {
                    Layout.fillWidth: true
                    enabled: trayRef ? trayRef.killSwitchEnabled : false
                    text: (studio && studio.killSwitchActive) ? "恢复转发" : "⏻ Kill Switch"
                    onClicked: if (trayRef) trayRef.triggerKillSwitch()

                    contentItem: Text {
                        text: parent.text
                        font.pixelSize: 11
                        font.weight: Font.DemiBold
                        opacity: parent.enabled ? 1.0 : 0.45
                        color: (studio && studio.killSwitchActive) ? "#ffffff" : Theme.red
                        horizontalAlignment: Text.AlignHCenter
                        verticalAlignment: Text.AlignVCenter
                    }
                    background: Rectangle {
                        radius: 6
                        implicitHeight: 28
                        color: (studio && studio.killSwitchActive) ? Theme.redSolid : Theme.redSoft
                        border.color: (studio && studio.killSwitchActive) ? "#ef4444" : Theme.redBorder
                    }
                }
            }
        }
    }
}
