/*
*  This file is part of openauto project.
*  Copyright (C) 2018 f1x.studio (Michal Szwaj)
*
*  openauto is free software: you can redistribute it and/or modify
*  it under the terms of the GNU General Public License as published by
*  the Free Software Foundation; either version 3 of the License, or
*  (at your option) any later version.

*  openauto is distributed in the hope that it will be useful,
*  but WITHOUT ANY WARRANTY; without even the implied warranty of
*  MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
*  GNU General Public License for more details.
*
*  You should have received a copy of the GNU General Public License
*  along with openauto. If not, see <http://www.gnu.org/licenses/>.
*/

#pragma once

#include <QObject>
#include <QKeyEvent>
#include <QPointF>
#include "IInputDevice.hpp"
#include "openauto/Configuration/IConfiguration.hpp"

class QWidget;
class QMouseEvent;
class QTouchEvent;

namespace openauto
{
namespace projection
{

class InputDevice: public QObject, public IInputDevice, boost::noncopyable
{
    Q_OBJECT

public:
    InputDevice(QObject& parent, configuration::IConfiguration::Pointer configuration, const QRect& touchscreenGeometry, const QRect& videoGeometry);

    void start(IInputDeviceEventHandler& eventHandler) override;
    void stop() override;
    ButtonCodes getSupportedButtonCodes() const override;
    bool eventFilter(QObject* obj, QEvent* event) override;
    bool hasTouchscreen() const override;
    QRect getTouchscreenGeometry() const override;
    void setTouchscreenGeometry(QRect& touchscreenGeometry);
    void setDisplayGeometry(const QRect& displayGeometry);

private:
    void setVideoGeometry();
    bool isKeyEventAllowed(QObject* obj, QWidget* activeArea) const;
    bool shouldHandleInputEvent(QObject* obj, QWidget* activeArea, const QPointF* localPos, const QPointF* globalPos, QPointF* outAreaPos) const;
    bool handleKeyEvent(QEvent* event, QKeyEvent* key);
    void dispatchKeyEvent(ButtonEvent event);
    bool handleTouchEvent(QEvent* event);
    bool handleMouseEvent(QMouseEvent* event, const QPointF& areaPos);
    bool handleQTouchEvent(QTouchEvent* event, const QPointF& areaPos);

    QObject& parent_;
    configuration::IConfiguration::Pointer configuration_;
    QRect touchscreenGeometry_;
    QRect displayGeometry_;
    IInputDeviceEventHandler* eventHandler_;
    std::mutex mutex_;
    bool touchActive_ = false;
};

}
}
