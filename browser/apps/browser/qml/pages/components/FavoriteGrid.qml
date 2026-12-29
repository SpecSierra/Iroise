/****************************************************************************
**
** Copyright (c) 2014 - 2021 Jolla Ltd.
** Copyright (c) 2021 Open Mobile Platform LLC.
**
****************************************************************************/

/* This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this file,
 * You can obtain one at http://mozilla.org/MPL/2.0/. */

import QtQuick 2.0
import Sailfish.Silica 1.0
import harbour.iroise 1.0
import "../../shared" as Shared

Shared.IconGrid {
    id: favoriteGrid

    property real menuHeight
    property int footerHeight: Theme.itemSizeLarge

    signal load(string url)
    signal newTab(string url)
    signal share(string url, string title)

    pageHeight: Math.ceil(browserPage.height + pageStack.panelSize)
    rows: Math.floor(pageHeight / minimumCellHeight)
    columns: Math.floor(browserPage.width / minimumCellWidth)

    function fetchAndSaveBookmark() {
        var webPage = webView && webView.contentItem
        if (webPage) {
            // Browsing already learned this host's favicon on load; reuse it
            // rather than re-deriving one, which also avoids replacing a real
            // icon with a page thumbnail below.
            var learned = FaviconManager.get("history", webPage.url.toString())
            if (learned) {
                bookmarkModel.add(webPage.url, webPage.title || webPage.url, learned, true)
                return
            }

            // Fetcher itself does async fetching. No need to create this asynchronously.
            var fetcher = iconFetcher.createObject(favoriteGrid,
                                                   {
                                                       "url": webPage.url,
                                                       "title": webPage.title,
                                                       "webPage": webPage
                                                   })
            fetcher.fetch(webPage.favicon)
        }
    }

    currentIndex: -1

    displaced: Transition { NumberAnimation { properties: "x,y"; easing.type: Easing.InOutQuad; duration: 200 } }
    cacheBuffer: cellHeight * 2

    footer: Item {
        width: 1
        height: favoriteGrid.footerHeight
    }

    delegate: FavoriteItem {
        id: favoriteItem

        signal addToLauncher
        signal editBookmark

        menu: favoriteContextMenu
        openMenuOnPressAndHold: false

        onMenuOpenChanged: {
            favoriteGrid.menuHeight = (menuOpen && historyContainer.showHistoryList)
                                      ? cellHeight : 0
        }

        onAddToLauncher: {
            // url, title, favicon
            pageStack.animatorPush("AddToAppGridDialog.qml",
                                   {
                                       "url": url,
                                       "title": title,
                                       "icon": favicon,
                                       "desktopBookmarkWriter": desktopBookmarkWriter,
                                       "bookmarkWriterParent": pageStack
                                   })
        }

        onEditBookmark: {
            // index, url, title
            pageStack.animatorPush(editDialog,
                                   {
                                       // Defined in BookmarkItem.qml
                                       // "Edit bookmark"
                                       "description": qsTrId("sailfish_browser-he-edit-bookmark"),
                                       "url": url,
                                       "title": title,
                                       // The grid shows a filtered model; edit() takes a source row.
                                       "index": bookmarkModel.indexOfId(model.bookmarkId),
                                   })
        }

        onClicked: favoriteGrid.load(model.url, model.title)
        onShowContextMenuChanged: {
            if (showContextMenu) {
                openMenu(
                            {
                                "view": favoriteGrid,
                                "delegate": favoriteItem,
                                "title": model.title,
                                "url": model.url,
                                "bookmarkId": model.bookmarkId
                            })
            }
        }

        GridView.onAdd: AddAnimation { target: favoriteItem }
    }


    FavoriteContextMenu {
        id: favoriteContextMenu
    }

    VerticalScrollDecorator {
        parent: favoriteGrid
        anchors.rightMargin: -(browserPage.width - favoriteGrid.width) / 2
        flickable: favoriteGrid
    }

    Component {
        id: desktopBookmarkWriter
        DesktopBookmarkWriter {
            onSaved: destroy()
        }
    }

    Component {
        id: iconFetcher

        DataFetcher {
            id: fetcher

            property url url
            property string title
            property var webPage

            minimumIconSize: Theme.iconSizeSmallPlus

            onDataChanged: {
                if (hasAcceptedTouchIcon)
                    bookmarkModel.updateFavoriteIcon(url, data, hasAcceptedTouchIcon)
                fetcher.destroy()
            }

            Component.onCompleted: {
                // Add bookmark immediately with the defaultIcon. Update the favorite
                // asynchronously.
                bookmarkModel.add(url, title || url, defaultIcon, true)
            }
        }
    }

    Component {
        id: editDialog
        BookmarkEditDialog {
            onAccepted: bookmarkModel.edit(index, editedUrl, editedTitle)
        }
    }
}
