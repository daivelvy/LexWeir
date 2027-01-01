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

    ColumnLayout {
        anchors.fill: parent
        spacing: 0

        TopBar {
            Layout.fillWidth: true
            Layout.preferredHeight: 48
        }

        // Disconnected degraded banner (keeps local draft intact)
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
                    text: "⚠️ ControlPlane Disconnected — " + (studio ? studio.connectionError : "") + "（本地草稿已安全保留，不会丢失）"
                    color: Theme.amber
                    font.pixelSize: 12
                    elide: Text.ElideRight
                    Layout.fillWidth: true
                }

                Button {
                    text: "重试连接"
                    onClicked: studio.refreshFromControlPlane(true)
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

        // Main Workspace: Left Sidebar + Page Canvas + Right Slide-out Drawer
        RowLayout {
            Layout.fillWidth: true
            Layout.fillHeight: true
            spacing: 0

            Sidebar {
                Layout.preferredWidth: 224
                Layout.fillHeight: true
            }

            Item {
                Layout.fillWidth: true
                Layout.fillHeight: true
                Layout.minimumWidth: 460
                clip: true

                PoolsPage {
                    anchors.fill: parent
                    visible: !studio || studio.activePage === "pools"
                }

                AgentsPage {
                    anchors.fill: parent
                    visible: studio && studio.activePage === "agents"
                }

                SandboxPage {
                    anchors.fill: parent
                    visible: studio && studio.activePage === "sandbox"
                }
            }

            UpstreamDrawer {
                visible: studio && studio.activePage === "pools" && studio.selectedUpstreamId.length > 0 && !studio.xrayDrawerVisible
                Layout.preferredWidth: visible ? (root.width < 1240 ? 376 : 420) : 0
                Layout.fillHeight: true
            }

            AgentDrawer {
                visible: studio && studio.activePage === "agents" && studio.selectedAgentId.length > 0 && !studio.xrayDrawerVisible
                Layout.preferredWidth: visible ? (root.width < 1240 ? 376 : 420) : 0
                Layout.fillHeight: true
            }

            // Production X-Ray v1 Inspection Drawer (Tab 1: Route Summary | Tab 2: XRayInspectorView)
            Rectangle {
                visible: studio && studio.xrayDrawerVisible
                Layout.preferredWidth: visible ? (root.width < 1240 ? 430 : 540) : 0
                Layout.fillHeight: true
                color: Theme.bgSidebar

                Rectangle {
                    anchors.top: parent.top
                    anchors.bottom: parent.bottom
                    anchors.left: parent.left
                    width: 1
                    color: Theme.border
                }

                ColumnLayout {
                    anchors.fill: parent
                    anchors.margins: 12
                    spacing: 10

                    RowLayout {
                        Layout.fillWidth: true
                        spacing: 8
                        Text {
                            text: "🔬 生产流量检视抽屉 (零明文)"
                            color: Theme.textPrimary
                            font.pixelSize: 13
                            font.weight: Font.DemiBold
                            Layout.fillWidth: true
                            elide: Text.ElideRight
                        }
                        Button {
                            text: "↻"
                            onClicked: studio.refreshTrafficTraces()
                            contentItem: Text {
                                text: parent.text
                                color: Theme.textSecondary
                                font.pixelSize: 13
                                horizontalAlignment: Text.AlignHCenter
                                verticalAlignment: Text.AlignVCenter
                            }
                            background: Rectangle {
                                radius: 5
                                implicitWidth: 26
                                implicitHeight: 26
                                color: parent.hovered ? Theme.bgSurface2 : "transparent"
                            }
                        }
                        Button {
                            text: "✕"
                            onClicked: studio.closeProductionXRayDrawer()
                            contentItem: Text {
                                text: parent.text
                                color: Theme.textSecondary
                                font.pixelSize: 12
                                horizontalAlignment: Text.AlignHCenter
                                verticalAlignment: Text.AlignVCenter
                            }
                            background: Rectangle {
                                radius: 5
                                implicitWidth: 26
                                implicitHeight: 26
                                color: parent.hovered ? Theme.bgSurface2 : "transparent"
                            }
                        }
                    }

                    // Trace selector strip (redacted metadata only)
                    Flickable {
                        Layout.fillWidth: true
                        Layout.preferredHeight: 30
                        contentWidth: traceChipsRow.implicitWidth
                        contentHeight: height
                        clip: true

                        RowLayout {
                            id: traceChipsRow
                            spacing: 6
                            Repeater {
                                model: studio ? studio.trafficTraces : []
                                delegate: Button {
                                    required property var modelData
                                    readonly property bool isSel: studio && studio.selectedTrafficSeq === modelData.seq
                                    readonly property bool isBlk: !modelData.allowed
                                    text: (isBlk ? "🛡️ " : "✓ ") + "#" + modelData.seq + " " + modelData.agent + " (" + modelData.httpStatus + ")"
                                    onClicked: studio.selectTrafficTrace(modelData.seq)
                                    contentItem: Text {
                                        text: parent.text
                                        color: isSel ? Theme.accentText : (isBlk ? Theme.redTextLight : Theme.textSecondary)
                                        font.family: Theme.fontMono
                                        font.pixelSize: 10
                                        horizontalAlignment: Text.AlignHCenter
                                        verticalAlignment: Text.AlignVCenter
                                    }
                                    background: Rectangle {
                                        radius: 6
                                        implicitWidth: contentItem.implicitWidth + 14
                                        implicitHeight: 26
                                        color: isSel ? Theme.accentSoft : (isBlk ? Theme.redSoft : Theme.bgSurface)
                                        border.color: isSel ? Theme.accent : (isBlk ? Theme.redBorder : Theme.border)
                                    }
                                }
                            }
                        }
                    }

                    // Drawer Tabs (Tab 1: Route Summary | Tab 2: X-Ray Inspector v1)
                    RowLayout {
                        Layout.fillWidth: true
                        spacing: 6

                        Button {
                            Layout.fillWidth: true
                            text: "🚇 路由决策摘要"
                            onClicked: studio.setXRayDrawerTab("summary")
                            contentItem: Text {
                                text: parent.text
                                color: (studio && studio.xrayDrawerTab === "summary") ? Theme.accentText : Theme.textSecondary
                                font.pixelSize: 11
                                font.weight: (studio && studio.xrayDrawerTab === "summary") ? Font.DemiBold : Font.Medium
                                horizontalAlignment: Text.AlignHCenter
                                verticalAlignment: Text.AlignVCenter
                            }
                            background: Rectangle {
                                radius: 6
                                implicitHeight: 28
                                color: (studio && studio.xrayDrawerTab === "summary") ? Theme.accentSoft : Theme.bgSurface
                                border.color: (studio && studio.xrayDrawerTab === "summary") ? Theme.accent : Theme.border
                            }
                        }

                        Button {
                            Layout.fillWidth: true
                            text: "🔬 X-Ray 透视 (零明文)"
                            onClicked: studio.setXRayDrawerTab("xray")
                            contentItem: Text {
                                text: parent.text
                                color: (!studio || studio.xrayDrawerTab === "xray") ? Theme.accentText : Theme.textSecondary
                                font.pixelSize: 11
                                font.weight: (!studio || studio.xrayDrawerTab === "xray") ? Font.DemiBold : Font.Medium
                                horizontalAlignment: Text.AlignHCenter
                                verticalAlignment: Text.AlignVCenter
                            }
                            background: Rectangle {
                                radius: 6
                                implicitHeight: 28
                                color: (!studio || studio.xrayDrawerTab === "xray") ? Theme.accentSoft : Theme.bgSurface
                                border.color: (!studio || studio.xrayDrawerTab === "xray") ? Theme.accent : Theme.border
                            }
                        }
                    }

                    // Tab 1: Compact Route Metadata Summary
                    Rectangle {
                        visible: studio && studio.xrayDrawerTab === "summary"
                        Layout.fillWidth: true
                        Layout.fillHeight: true
                        radius: 8
                        color: Theme.bgSurface
                        border.color: Theme.border

                        ColumnLayout {
                            id: xraySummaryCol
                            anchors.fill: parent
                            anchors.margins: 12
                            spacing: 8
                            readonly property var xm: studio ? studio.selectedTrafficXRay : ({})

                            Text {
                                text: xraySummaryCol.xm.hasData
                                      ? ("Agent: " + xraySummaryCol.xm.agent + " · HTTP " + xraySummaryCol.xm.httpStatus + (xraySummaryCol.xm.blockedZeroEgress ? " (FAIL-CLOSED)" : " (ALLOWED)"))
                                      : "暂无脱敏轨迹"
                                color: xraySummaryCol.xm.blockedZeroEgress ? Theme.red : Theme.green
                                font.pixelSize: 12
                                font.weight: Font.DemiBold
                            }
                            Text {
                                visible: Boolean(xraySummaryCol.xm.hasData)
                                text: "目标上游：" + (xraySummaryCol.xm.upstreamId || "-") + " (" + (xraySummaryCol.xm.trustTierCode || "") + ")\n"
                                      + "协议转换：" + (xraySummaryCol.xm.ingressProto || "") + " → " + (xraySummaryCol.xm.egressProto || "") + " (" + (xraySummaryCol.xm.toolMode || "") + ")\n"
                                      + "模型映射：" + (xraySummaryCol.xm.modelIn || "-") + " → " + (xraySummaryCol.xm.modelOut || "-") + "\n"
                                      + "思考档位：" + (xraySummaryCol.xm.effortIn || "-") + " → " + (xraySummaryCol.xm.effortOut || "-") + "\n"
                                      + "网关纯开销：" + (xraySummaryCol.xm.gatewayOverheadUs || 0) + " µs\n"
                                      + "围栏规则：" + (xraySummaryCol.xm.confidentialRuleLabel || "无")
                                color: Theme.textSecondary
                                font.family: Theme.fontMono
                                font.pixelSize: 11
                                wrapMode: Text.WordWrap
                                Layout.fillWidth: true
                            }
                            Item { Layout.fillHeight: true }
                        }
                    }

                    // Tab 2: Production X-Ray v1 View (XRayInspectorView.qml)
                    XRayInspectorView {
                        visible: !studio || studio.xrayDrawerTab === "xray"
                        Layout.fillWidth: true
                        Layout.fillHeight: true
                        xrayData: studio ? studio.selectedTrafficXRay : ({})
                        onOpenSandboxRequested: {
                            studio.closeProductionXRayDrawer()
                            studio.setActivePage("sandbox")
                            studio.setSandboxTab("xray")
                        }
                        onRefreshRequested: studio.refreshTrafficTraces()
                    }
                }
            }
        }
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
