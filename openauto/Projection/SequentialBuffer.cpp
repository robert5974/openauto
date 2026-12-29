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

#include "openauto/Projection/SequentialBuffer.hpp"
#include <QMetaObject>
#include <QThread>
#include <algorithm>

namespace openauto
{
namespace projection
{

SequentialBuffer::SequentialBuffer(size_t capacity, size_t frameSize)
    : frameSize_(std::max<size_t>(1, frameSize))
    , data_(std::max<size_t>(frameSize_, (capacity / std::max<size_t>(1, frameSize)) * std::max<size_t>(1, frameSize)))
{
}

bool SequentialBuffer::isSequential() const
{
    return true;
}

bool SequentialBuffer::open(OpenMode mode)
{
    std::lock_guard<decltype(mutex_)> lock(mutex_);
    data_.clear();
    readyReadPending_.store(false, std::memory_order_relaxed);
    return QIODevice::open(mode);
}

void SequentialBuffer::close()
{
    {
        std::lock_guard<decltype(mutex_)> lock(mutex_);
        data_.clear();
        readyReadPending_.store(false, std::memory_order_relaxed);
    }
    QIODevice::close();
}

void SequentialBuffer::clear()
{
    std::lock_guard<decltype(mutex_)> lock(mutex_);
    data_.clear();
    readyReadPending_.store(false, std::memory_order_relaxed);
}

size_t SequentialBuffer::bufferedBytes() const
{
    std::lock_guard<decltype(mutex_)> lock(mutex_);
    return data_.size();
}

void SequentialBuffer::notifyReadyRead()
{
    if(QThread::currentThread() == this->thread())
    {
        if(this->isOpen())
        {
            emit readyRead();
        }
    }
    else if(!readyReadPending_.exchange(true, std::memory_order_acq_rel))
    {
        QMetaObject::invokeMethod(
            this,
            [this]() {
                readyReadPending_.store(false, std::memory_order_release);
                if(this->isOpen())
                {
                    emit readyRead();
                }
            },
            Qt::QueuedConnection);
    }
}

qint64 SequentialBuffer::readData(char *data, qint64 maxlen)
{
    std::lock_guard<decltype(mutex_)> lock(mutex_);

    if(data_.empty() || maxlen <= 0)
    {
        return 0;
    }

    size_t len = std::min<size_t>(static_cast<size_t>(maxlen), data_.size());
    if(frameSize_ > 1 && len >= frameSize_)
    {
        len = (len / frameSize_) * frameSize_;
    }

    std::copy(data_.begin(), data_.begin() + len, data);
    data_.erase_begin(len);

    return static_cast<qint64>(len);
}

qint64 SequentialBuffer::writeData(const char *data, qint64 len)
{
    if(len <= 0 || data == nullptr)
    {
        return 0;
    }

    {
        std::lock_guard<decltype(mutex_)> lock(mutex_);
        const size_t ulen = static_cast<size_t>(len);
        const size_t cap = data_.capacity();

        if(ulen >= cap)
        {
            const size_t keep = (cap / frameSize_) * frameSize_;
            size_t skip = ulen - keep;
            if(frameSize_ > 1)
            {
                const size_t rem = skip % frameSize_;
                if(rem != 0)
                {
                    skip += (frameSize_ - rem);
                }
            }
            data_.clear();
            if(skip < ulen)
            {
                data_.insert(data_.end(), data + skip, data + ulen);
            }
        }
        else
        {
            if(data_.size() + ulen > cap)
            {
                const size_t overflow = (data_.size() + ulen) - cap;
                size_t drop = ((overflow + frameSize_ - 1) / frameSize_) * frameSize_;
                drop = std::min(drop, data_.size());
                data_.erase_begin(drop);
            }
            data_.insert(data_.end(), data, data + ulen);
        }
    }

    this->notifyReadyRead();

    return len;
}

qint64 SequentialBuffer::size() const
{
    return this->bytesAvailable();
}

qint64 SequentialBuffer::pos() const
{
    return 0;
}

bool SequentialBuffer::seek(qint64)
{
    return false;
}

bool SequentialBuffer::atEnd() const
{
    return false;
}

bool SequentialBuffer::reset()
{
    this->clear();
    return true;
}

qint64 SequentialBuffer::bytesAvailable() const
{
    if(!this->isOpen())
    {
        return 0;
    }

    std::lock_guard<decltype(mutex_)> lock(mutex_);
    return QIODevice::bytesAvailable() + std::max<qint64>(1, static_cast<qint64>(data_.size()));
}

bool SequentialBuffer::canReadLine() const
{
    return true;
}

}
}
