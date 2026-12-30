import QtQuick
import QtQuick.Controls
import QtQuick.Layouts

Rectangle {
    id: backdrop
    visible: studio && studio.modalVisible
    color: "#b805070c"
    z: 80

    MouseArea {
        anchors.fill: parent
        onClicked: studio.closeModal()
    }

    Rectangle {
        anchors.centerIn: parent
        width: Math.min(560, parent.width - 48)
        implicitHeight: modalCol.implicitHeight
        radius: 12
        color: Theme.bgSurface
        border.color: Theme.borderStrong

        // Prevent clicks inside modal from dismissing backdrop
        MouseArea {
            anchors.fill: parent
            onClicked: function(mouse) { mouse.accepted = true }
        }

        ColumnLayout {
            id: modalCol
            anchors.left: parent.left
            anchors.right: parent.right
            spacing: 0

            // Header
            Item {
                Layout.fillWidth: true
                Layout.preferredHeight: 46

                RowLayout {
                    anchors.fill: parent
                    anchors.leftMargin: 16
                    anchors.rightMargin: 12
                    Text {
                        text: studio ? studio.modalTitle : ""
                        color: Theme.textPrimary
                        font.pixelSize: 14
                        font.weight: Font.DemiBold
                        Layout.fillWidth: true
                        elide: Text.ElideRight
                    }
                    Button {
                        text: "✕"
                        onClicked: studio.closeModal()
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

                Rectangle {
                    anchors.left: parent.left
                    anchors.right: parent.right
                    anchors.bottom: parent.bottom
                    height: 1
                    color: Theme.border
                }
            }

            // Body
            ColumnLayout {
                Layout.fillWidth: true
                Layout.margins: 16
                spacing: 10

                Rectangle {
                    visible: studio && studio.modalSummary.length > 0
                    Layout.fillWidth: true
                    radius: 7
                    color: (studio && (studio.modalKind === "validation_error"))
                           ? Theme.redSoft
                           : Theme.orangeSoft
                    border.color: (studio && (studio.modalKind === "validation_error"))
                                  ? Theme.redBorder
                                  : Theme.orangeBorder
                    implicitHeight: summaryText.implicitHeight + 18

                    Text {
                        id: summaryText
                        anchors.fill: parent
                        anchors.margins: 9
                        text: studio ? studio.modalSummary : ""
                        color: (studio && studio.modalKind === "validation_error")
                               ? Theme.redTextLight
                               : "#fed7aa"
                        font.pixelSize: 12
                        wrapMode: Text.WordWrap
                    }
                }

                Rectangle {
                    visible: studio && studio.modalCodeBlock.length > 0
                    Layout.fillWidth: true
                    radius: 7
                    color: Theme.bgCode
                    border.color: Theme.border
                    implicitHeight: Math.min(220, codeText.implicitHeight + 20)

                    Flickable {
                        anchors.fill: parent
                        anchors.margins: 10
                        contentWidth: width
                        contentHeight: codeText.implicitHeight
                        clip: true

                        Text {
                            id: codeText
                            width: parent.width
                            text: studio ? studio.modalCodeBlock : ""
                            color: "#d1d9e8"
                            font.family: Theme.fontMono
                            font.pixelSize: 12
                            wrapMode: Text.WrapAnywhere
                        }
                    }
                }

                Text {
                    visible: studio && studio.modalDetail.length > 0
                    Layout.fillWidth: true
                    text: studio ? studio.modalDetail : ""
                    color: Theme.textSecondary
                    font.pixelSize: 12
                    wrapMode: Text.WordWrap
                }
            }

            // Footer
            Rectangle {
                Layout.fillWidth: true
                Layout.preferredHeight: 50
                color: Theme.bgSidebar
                radius: 12

                Rectangle {
                    anchors.left: parent.left
                    anchors.right: parent.right
                    anchors.top: parent.top
                    height: 1
                    color: Theme.border
                }

                RowLayout {
                    anchors.fill: parent
                    anchors.leftMargin: 16
                    anchors.rightMargin: 16
                    spacing: 8

                    Item { Layout.fillWidth: true }

                    Button {
                        text: "取消"
                        onClicked: studio.closeModal()
                        contentItem: Text {
                            text: parent.text
                            color: Theme.textPrimary
                            font.pixelSize: 12
                            horizontalAlignment: Text.AlignHCenter
                            verticalAlignment: Text.AlignVCenter
                        }
                        background: Rectangle {
                            radius: 6
                            implicitWidth: 64
                            implicitHeight: 30
                            color: parent.hovered ? Theme.bgHover : Theme.bgSurface2
                            border.color: Theme.borderStrong
                        }
                    }

                    Button {
                        text: studio ? studio.modalPrimaryLabel : "确认"
                        onClicked: studio.confirmModalAction()
                        contentItem: Text {
                            text: parent.text
                            color: (studio && studio.modalPrimaryDanger) ? Theme.red : "#091124"
                            font.pixelSize: 12
                            font.weight: Font.DemiBold
                            horizontalAlignment: Text.AlignHCenter
                            verticalAlignment: Text.AlignVCenter
                        }
                        background: Rectangle {
                            radius: 6
                            implicitWidth: Math.max(92, contentItem.implicitWidth + 24)
                            implicitHeight: 30
                            color: (studio && studio.modalPrimaryDanger)
                                   ? Theme.redSoft
                                   : (parent.hovered ? "#739eff" : Theme.accent)
                            border.color: (studio && studio.modalPrimaryDanger)
                                          ? Theme.redBorder
                                          : Theme.accent
                        }
                    }
                }
            }
        }
    }
}
