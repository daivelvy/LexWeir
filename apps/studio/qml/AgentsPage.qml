import QtQuick
import QtQuick.Controls
import QtQuick.Layouts

Item {
    id: agentsPage

    ScrollView {
        anchors.fill: parent
        contentWidth: availableWidth
        clip: true

        ColumnLayout {
            width: agentsPage.width - 44
            x: 22
            y: 18
            spacing: 14

            RowLayout {
                Layout.fillWidth: true
                spacing: 10
                ColumnLayout {
                    Layout.fillWidth: true
                    spacing: 2
                    Text {
                        text: "Agent 接入与路由 (Agents & Routing)"
                        color: Theme.textPrimary
                        font.pixelSize: 17
                        font.weight: Font.DemiBold
                    }
                    Text {
                        text: "支持零侵入 lexweir wrap 与可逆托管双模式；配置变更编译为 RCU 路由快照。"
                        color: Theme.textSecondary
                        font.pixelSize: 12
                        wrapMode: Text.WordWrap
                        Layout.fillWidth: true
                    }
                }

                Button {
                    text: "📦 团队配置包 (.lexweir-pack)"
                    onClicked: {
                        studio.setActivePage("sandbox")
                        studio.setSandboxTab("pack")
                    }
                    contentItem: Text {
                        text: parent.text
                        color: Theme.accentText
                        font.pixelSize: 12
                        font.weight: Font.Medium
                        horizontalAlignment: Text.AlignHCenter
                        verticalAlignment: Text.AlignVCenter
                    }
                    background: Rectangle {
                        radius: 6
                        implicitWidth: 184
                        implicitHeight: 30
                        color: parent.hovered ? "#355b8cff" : Theme.accentSoft
                        border.color: Theme.accent
                    }
                }
            }

            GridLayout {
                Layout.fillWidth: true
                columns: agentsPage.width >= 760 ? 2 : 1
                columnSpacing: 12
                rowSpacing: 12

                Repeater {
                    model: studio ? studio.agents : []

                    delegate: Rectangle {
                        id: agentCard
                        required property var modelData
                        readonly property bool isSelected: studio && studio.selectedAgentId === modelData.id
                        readonly property bool isDrift: modelData.attachMode === "drift"
                        readonly property bool isDangling: Boolean(modelData.isDangling)
                        readonly property bool isBlocked: Boolean(modelData.enterpriseBlocked)

                        Layout.fillWidth: true
                        radius: 10
                        opacity: isBlocked ? 0.56 : 1.0
                        color: Theme.bgSurface
                        border.color: {
                            if (isSelected) return Theme.accent
                            if (isDangling) return Theme.redBorder
                            if (isDrift) return Theme.orangeBorder
                            return cardMouse.containsMouse ? Theme.borderStrong : Theme.border
                        }
                        border.width: isSelected ? 2 : 1
                        implicitHeight: agentCardCol.implicitHeight + 28

                        MouseArea {
                            id: cardMouse
                            anchors.fill: parent
                            hoverEnabled: true
                            cursorShape: Qt.PointingHandCursor
                            onClicked: studio.selectAgent(modelData.id)
                        }

                        ColumnLayout {
                            id: agentCardCol
                            anchors.left: parent.left
                            anchors.right: parent.right
                            anchors.top: parent.top
                            anchors.margins: 14
                            spacing: 10

                            // Card Header: Icon + Name + 4-state Badge
                            RowLayout {
                                Layout.fillWidth: true
                                spacing: 10

                                Rectangle {
                                    width: 34
                                    height: 34
                                    radius: 9
                                    color: Theme.bgSurface2
                                    border.color: Theme.borderStrong
                                    Text {
                                        anchors.centerIn: parent
                                        text: modelData.icon
                                        color: Theme.textPrimary
                                        font.pixelSize: 13
                                        font.weight: Font.Bold
                                    }
                                }

                                ColumnLayout {
                                    Layout.fillWidth: true
                                    spacing: 1
                                    Text {
                                        text: modelData.name
                                        color: Theme.textPrimary
                                        font.pixelSize: 14
                                        font.weight: Font.DemiBold
                                        elide: Text.ElideRight
                                        Layout.fillWidth: true
                                    }
                                    Text {
                                        text: "agent: " + modelData.id
                                        color: Theme.textMuted
                                        font.family: Theme.fontMono
                                        font.pixelSize: 11
                                    }
                                }

                                Rectangle {
                                    radius: 5
                                    implicitHeight: 21
                                    implicitWidth: badgeText.implicitWidth + 14
                                    color: {
                                        if (agentCard.isBlocked) return Theme.indigoSoft
                                        if (agentCard.isDangling) return Theme.redSoft
                                        if (modelData.attachMode === "wrap") return Theme.greenSoft
                                        if (modelData.attachMode === "managed") return Theme.blueSoft
                                        if (modelData.attachMode === "drift") return Theme.orangeSoft
                                        return Theme.bgSurface2
                                    }
                                    border.color: {
                                        if (agentCard.isBlocked) return Theme.indigoBorder
                                        if (agentCard.isDangling) return Theme.redBorder
                                        if (modelData.attachMode === "wrap") return Theme.greenBorder
                                        if (modelData.attachMode === "managed") return Theme.blueBorder
                                        if (modelData.attachMode === "drift") return Theme.orangeBorder
                                        return Theme.border
                                    }

                                    Text {
                                        id: badgeText
                                        anchors.centerIn: parent
                                        font.pixelSize: 11
                                        color: {
                                            if (agentCard.isBlocked) return Theme.indigoText
                                            if (agentCard.isDangling) return Theme.red
                                            if (modelData.attachMode === "wrap") return Theme.green
                                            if (modelData.attachMode === "managed") return Theme.blue
                                            if (modelData.attachMode === "drift") return Theme.orange
                                            return Theme.textSecondary
                                        }
                                        text: {
                                            if (agentCard.isBlocked) return "🔒 企业已禁用"
                                            if (agentCard.isDangling) return "上游不可用 (fail-closed)"
                                            if (modelData.attachMode === "wrap") return "Wrap 零侵入"
                                            if (modelData.attachMode === "managed") return "已托管 · 可无痕还原"
                                            if (modelData.attachMode === "drift") return "⚠️ 配置已漂移"
                                            return "未接入"
                                        }
                                    }
                                }
                            }

                            // One-click Copy Endpoint Bar
                            Rectangle {
                                Layout.fillWidth: true
                                implicitHeight: 28
                                radius: 6
                                color: Theme.bgInput
                                border.color: Theme.border

                                RowLayout {
                                    anchors.fill: parent
                                    anchors.leftMargin: 8
                                    anchors.rightMargin: 8
                                    spacing: 8

                                    Text {
                                        text: modelData.endpoint
                                        color: Theme.textSecondary
                                        font.family: Theme.fontMono
                                        font.pixelSize: 11
                                        elide: Text.ElideRight
                                        Layout.fillWidth: true
                                    }
                                    Text {
                                        text: "复制"
                                        color: Theme.accent
                                        font.pixelSize: 11
                                        font.weight: Font.Medium
                                    }
                                }

                                MouseArea {
                                    anchors.fill: parent
                                    cursorShape: Qt.PointingHandCursor
                                    onClicked: function(mouse) {
                                        mouse.accepted = true
                                        studio.copyToClipboard(modelData.endpoint)
                                    }
                                }
                            }

                            // Route & Thinking Summary Box
                            Rectangle {
                                Layout.fillWidth: true
                                radius: 7
                                color: "#06ffffff"
                                border.color: Theme.border
                                implicitHeight: sumCol.implicitHeight + 16

                                ColumnLayout {
                                    id: sumCol
                                    anchors.fill: parent
                                    anchors.margins: 8
                                    spacing: 5

                                    RowLayout {
                                        Layout.fillWidth: true
                                        Text {
                                            text: "默认上游"
                                            color: Theme.textMuted
                                            font.pixelSize: 12
                                            Layout.fillWidth: true
                                        }
                                        Text {
                                            text: modelData.defaultUpstream
                                            color: agentCard.isDangling ? Theme.red : Theme.textPrimary
                                            font.family: Theme.fontMono
                                            font.pixelSize: 12
                                        }
                                        Rectangle {
                                            visible: modelData.upstreamTierCode.length > 0
                                            radius: 4
                                            implicitHeight: 17
                                            implicitWidth: upTierTxt.implicitWidth + 10
                                            color: Theme.tierBg(modelData.upstreamTier)
                                            border.color: Theme.tierBorder(modelData.upstreamTier)
                                            Text {
                                                id: upTierTxt
                                                anchors.centerIn: parent
                                                text: modelData.upstreamTierCode
                                                color: Theme.tierFg(modelData.upstreamTier)
                                                font.pixelSize: 10
                                                font.weight: Font.Bold
                                            }
                                        }
                                    }

                                    RowLayout {
                                        Layout.fillWidth: true
                                        Text {
                                            text: "模型与思考"
                                            color: Theme.textMuted
                                            font.pixelSize: 12
                                        }
                                        Text {
                                            text: modelData.modelSummary
                                            color: Theme.textSecondary
                                            font.family: Theme.fontMono
                                            font.pixelSize: 11
                                            elide: Text.ElideRight
                                            horizontalAlignment: Text.AlignRight
                                            Layout.fillWidth: true
                                        }
                                    }
                                }
                            }
                        }
                    }
                }
            }

            Item { Layout.preferredHeight: 20 }
        }
    }
}
