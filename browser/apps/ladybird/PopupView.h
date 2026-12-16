/*
 * Iroise: the page of an extension's popup (LB_EMBED_EXTENSION_POPUP).
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#pragma once

#include "EngineView.h"

#include <QGuiApplication>
#include <QInputMethod>

// An engine view the engine opened for a popup: set `popupView` to its number and `page` to the tab it is part of,
// whose pixel ratio it takes. Destroying the item closes the popup.
class PopupView : public EngineView {
    Q_OBJECT
    Q_PROPERTY(int popupView READ popupView WRITE setPopupView NOTIFY popupViewChanged)
    Q_PROPERTY(QQuickItem* page READ page WRITE setPage NOTIFY pageChanged)

public:
    explicit PopupView(QQuickItem* parent = nullptr)
        : EngineView(parent)
    {
        connect(this, &EngineView::pageWantsTextInputChanged, this, [this] { updateTextInput(); });
    }
    // The keyboard goes with the popup.
    ~PopupView() override
    {
        if (hasActiveFocus())
            QGuiApplication::inputMethod()->hide();
    }

    int popupView() const { return m_popupView; }
    void setPopupView(int view)
    {
        if (view == m_popupView || view == 0)
            return;
        m_popupView = view;
        adoptEngineView(static_cast<quint32>(view));
        emit popupViewChanged();
    }

    QQuickItem* page() const { return m_page; }
    void setPage(QQuickItem* page)
    {
        if (page == m_page)
            return;
        m_page = page;
        if (EngineView* view = qobject_cast<EngineView*>(page))
            setDeviceScaleFactor(view->deviceScaleFactor());
        emit pageChanged();
    }

signals:
    void popupViewChanged();
    void pageChanged();

protected:
    void textInputStillWanted() override { showKeyboard(); }

private:
    int m_popupView = 0;
    QQuickItem* m_page = nullptr;
};
