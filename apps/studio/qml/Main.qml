import QtQuick
import QtQuick.Controls
import QtQuick.Layouts
import QtQuick.Window

ApplicationWindow {
    id: root
    visible: true
    width: 1320
    height: 820
    minimumWidth: 1120
    minimumHeight: 720
    color: Theme.bgApp
    title: "LexWeir Studio — " + (studio ? studio.modeLabel : "Control Plane")

    property bool trayPopoverVisible: false

    ColumnLayout {
        anchors.fill: parent
        spacing: 0

        TopBar {
            Layout.fillWidth: true
            Layout.preferredHeight: 48
            trayPopoverOpen: root.trayPopoverVisible
            onToggleTrayPopoverRequested: root.trayPopoverVisible = !root.trayPopoverVisible
        }

        // Disconnected degraded banner (keeps local draft & offline traffic snapshot intact)
        Rectangle {
            visible: studio && !studio.connected
            Layout.fillWidth: true
            Layout.preferredHeight: visible ? 38 : 0
            color: Theme.amberSoft
            border.width: 0

            Rectangle {
                anchors.left: parent.left
                anchors.right: parent.right
                anchors.bottom: parent.bottom
                height: 1
                color: Theme.amberBorder
            }

            RowLayout {
                anchors.fill: parent
                anchors.leftMargin: 16
                anchors.rightMargin: 16
                spacing: 10

                Text {
                    text: "⚠️ ControlPlane Disconnected — " + (studio ? studio.connectionError : "") + "（离线流量快照与本地草稿已保留，写操作已安全置灰）"
                    color: Theme.amber
                    font.pixelSize: 12
                    elide: Text.ElideRight
                    Layout.fillWidth: true
                }

                Button {
                    text: "重试连接"
                    onClicked: {
                        studio.refreshFromControlPlane(true)
                        if (studio && studio.traffic) {
                            studio.traffic.refreshTraffic(false)
                        }
                    }
                    contentItem: Text {
                        text: parent.text
                        color: Theme.textPrimary
                        font.pixelSize: 11
                        font.weight: Font.Medium
                        horizontalAlignment: Text.AlignHCenter
                        verticalAlignment: Text.AlignVCenter
                    }
                    background: Rectangle {
                        radius: 6
                        color: parent.hovered ? Theme.bgHover : Theme.bgSurface2
                        border.color: Theme.amberBorder
                        implicitWidth: 74
                        implicitHeight: 26
                    }
                }
            }
        }

        // Kill Switch Fail-Closed banner
        Rectangle {
            visible: studio && studio.killSwitchActive
            Layout.fillWidth: true
            Layout.preferredHeight: visible ? 38 : 0
            color: Theme.redSoft

            Rectangle {
                anchors.left: parent.left
                anchors.right: parent.right
                anchors.bottom: parent.bottom
                height: 1
                color: Theme.redBorder
            }

            RowLayout {
                anchors.fill: parent
                anchors.leftMargin: 16
                anchors.rightMargin: 16
                spacing: 12

                Text {
                    text: "紧急断流已激活（Fail-Closed）— 所有 Agent 新请求均立即返回 503 gateway_killed，无任何流量发往上游。"
                    color: Theme.redTextLight
                    font.pixelSize: 12
                    font.weight: Font.Medium
                    elide: Text.ElideRight
                    Layout.fillWidth: true
                }

                Button {
                    text: "恢复网关流量"
                    onClicked: studio.toggleKillSwitch()
                    contentItem: Text {
                        text: parent.text
                        color: "#091124"
                        font.pixelSize: 11
                        font.weight: Font.DemiBold
                        horizontalAlignment: Text.AlignHCenter
                        verticalAlignment: Text.AlignVCenter
                    }
                    background: Rectangle {
                        radius: 6
                        color: parent.hovered ? "#739eff" : Theme.accent
                        implicitWidth: 96
                        implicitHeight: 26
                    }
                }
            }
        }

        // Audit-Only 15m Trial Window Banner
        Rectangle {
            visible: studio && studio.auditOnly && !studio.killSwitchActive
            Layout.fillWidth: true
            Layout.preferredHeight: visible ? 36 : 0
            color: Theme.amberSoft

            Rectangle {
                anchors.left: parent.left
                anchors.right: parent.right
                anchors.bottom: parent.bottom
                height: 1
                color: Theme.amberBorder
            }

            RowLayout {
                anchors.fill: parent
                anchors.leftMargin: 16
                anchors.rightMargin: 16
                spacing: 12

                Text {
                    text: "⚠️ Audit-Only 试运行已开启 — 命中 @confidential / .env.prod 的低信任请求将仅记录不阻断（倒计时 " + (studio ? studio.auditOnlyRemainingText : "15:00") + "）。"
                    color: "#fde68a"
                    font.pixelSize: 12
                    elide: Text.ElideRight
                    Layout.fillWidth: true
                }

                Button {
                    enabled: studio && studio.connected && !studio.auditOnlyLocked
                    text: "立即恢复强阻断 (Fail-Closed)"
                    onClicked: studio.setAuditOnlyMode(false, 0)
                    contentItem: Text {
                        text: parent.text
                        color: Theme.amber
                        font.pixelSize: 11
                        font.weight: Font.DemiBold
                        horizontalAlignment: Text.AlignHCenter
                        verticalAlignment: Text.AlignVCenter
                    }
                    background: Rectangle {
                        radius: 6
                        color: parent.hovered ? "#38fbbf24" : Theme.amberSoft
                        border.color: Theme.amberBorder
                        implicitWidth: 166
                        implicitHeight: 24
                    }
                }
            }
        }

        // Main Workspace: Left Sidebar + Page Canvas + Right Slide-out Drawer
        // Width math at 1120px minimum window: Sidebar(216) + Canvas(>=439) + TrafficDrawer(465) = 1120px (0 clipping)
        RowLayout {
            Layout.fillWidth: true
            Layout.fillHeight: true
            spacing: 0

            Sidebar {
                Layout.preferredWidth: 216
                Layout.fillHeight: true
            }

            Item {
                Layout.fillWidth: true
                Layout.fillHeight: true
                Layout.minimumWidth: 420
                clip: true

                TrafficPage {
                    anchors.fill: parent
                    visible: !studio || studio.activePage === "traffic"
                }

                PoolsPage {
                    anchors.fill: parent
                    visible: studio && studio.activePage === "pools"
                }

                AgentsPage {
                    anchors.fill: parent
                    visible: studio && studio.activePage === "agents"
                }
            }

            TrafficDrawer {
                visible: !studio || studio.activePage === "traffic"
                Layout.preferredWidth: visible ? 465 : 0
                Layout.fillHeight: true
            }

            UpstreamDrawer {
                visible: studio && studio.activePage === "pools" && studio.selectedUpstreamId.length > 0
                Layout.preferredWidth: visible ? (root.width < 1240 ? 376 : 420) : 0
                Layout.fillHeight: true
            }

            AgentDrawer {
                visible: studio && studio.activePage === "agents" && studio.selectedAgentId.length > 0
                Layout.preferredWidth: visible ? (root.width < 1240 ? 376 : 420) : 0
                Layout.fillHeight: true
            }
        }
    }

    // Floating Ambient System Tray Pulse Popover
    TrayPulsePopover {
        visible: root.trayPopoverVisible
        anchors.top: parent.top
        anchors.topMargin: 54
        anchors.right: parent.right
        anchors.rightMargin: 14
        z: 70
        onCloseRequested: root.trayPopoverVisible = false
    }

    StudioModal {
        anchors.fill: parent
    }

    // Floating Toast Notification
    Rectangle {
        id: toastBox
        visible: opacity > 0.01
        opacity: 0
        z: 100
        anchors.horizontalCenter: parent.horizontalCenter
        anchors.bottom: parent.bottom
        anchors.bottomMargin: 18
        radius: 8
        color: "#1f2638"
        border.color: Theme.borderStrong
        implicitWidth: Math.min(toastLabel.implicitWidth + 28, root.width - 64)
        implicitHeight: toastLabel.implicitHeight + 16

        Behavior on opacity {
            NumberAnimation { duration: 180 }
        }

        Text {
            id: toastLabel
            anchors.centerIn: parent
            width: Math.min(implicitWidth, root.width - 96)
            text: studio ? studio.toastMessage : ""
            color: Theme.textPrimary
            font.pixelSize: 12
            wrapMode: Text.WordWrap
            horizontalAlignment: Text.AlignHCenter
        }

        Timer {
            id: toastTimer
            interval: 2800
            onTriggered: toastBox.opacity = 0
        }

        Connections {
            target: studio
            function onToastChanged() {
                if (studio.toastMessage.length > 0) {
                    toastBox.opacity = 1
                    toastTimer.restart()
                }
            }
        }
    }
}
