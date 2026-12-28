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

#include "openauto/Projection/QtAudioOutput.hpp"
#include "OpenautoLog.hpp"
#include <QAudioDevice>
#include <QMetaObject>
#include <algorithm>

namespace openauto {
namespace projection {

QtAudioSinkWorker::QtAudioSinkWorker(const QAudioFormat &format,
                                     size_t bufferCapacity, size_t frameSize)
    : QObject(nullptr), audioFormat_(format),
      audioBuffer_(bufferCapacity, frameSize) {}

void QtAudioSinkWorker::createAudioOutput() {
  QAudioDevice device = QMediaDevices::defaultAudioOutput();
  if (device.isNull()) {
    OPENAUTO_LOG(error) << "[QtAudioOutput] No default audio output device.";
    return;
  }

  if (!device.isFormatSupported(audioFormat_)) {
    OPENAUTO_LOG(warning)
        << "[QtAudioOutput] Desired format not supported (rate="
        << audioFormat_.sampleRate() << ", ch=" << audioFormat_.channelCount()
        << ", fmt=" << static_cast<int>(audioFormat_.sampleFormat())
        << "), falling back to device preferred format.";
    QAudioFormat preferred = device.preferredFormat();
    if (preferred.isValid()) {
      audioFormat_ = preferred;
    }
  }

  OPENAUTO_LOG(info) << "[QtAudioOutput] Creating sink on dedicated thread: "
                     << device.description().toStdString()
                     << ", rate=" << audioFormat_.sampleRate()
                     << ", ch=" << audioFormat_.channelCount()
                     << ", bytesPerFrame=" << audioFormat_.bytesPerFrame();

  audioOutput_ = std::make_unique<QAudioSink>(device, audioFormat_);

  // ~100ms sink buffer gives smooth playback under PipeWire/PulseAudio without high A/V latency
  const qint64 bytesPerSec = audioFormat_.bytesForDuration(1000000);
  const qint64 sinkBufferBytes =
      std::max<qint64>(8192, (bytesPerSec * 100) / 1000);
  audioOutput_->setBufferSize(sinkBufferBytes);

  connect(audioOutput_.get(), &QAudioSink::stateChanged, this,
          &QtAudioSinkWorker::onStateChanged);
}

bool QtAudioSinkWorker::openBuffer() {
  if (audioBuffer_.isOpen()) {
    audioBuffer_.clear();
    return true;
  }
  return audioBuffer_.open(QIODevice::ReadWrite | QIODevice::Unbuffered);
}

void QtAudioSinkWorker::writeBuffer(
    const aasdk::common::DataConstBuffer &buffer) {
  if (buffer.cdata == nullptr || buffer.size == 0) {
    return;
  }
  audioBuffer_.write(reinterpret_cast<const char *>(buffer.cdata),
                     static_cast<qint64>(buffer.size));
}

void QtAudioSinkWorker::onStartPlayback() {
  playbackActive_.store(true, std::memory_order_release);

  if (!audioOutput_) {
    createAudioOutput();
  }
  if (!audioOutput_) {
    return;
  }

  if (!audioBuffer_.isOpen()) {
    audioBuffer_.open(QIODevice::ReadWrite | QIODevice::Unbuffered);
  }

  if (audioOutput_->state() != QAudio::ActiveState) {
    audioOutput_->start(&audioBuffer_);
  }
}

void QtAudioSinkWorker::onStopPlayback() {
  playbackActive_.store(false, std::memory_order_release);

  if (audioOutput_ && audioOutput_->state() != QAudio::StoppedState) {
    audioOutput_->stop();
  }
  // Flush any buffered stale PCM so next track/resume stays in sync with track status & video
  audioBuffer_.clear();
}

void QtAudioSinkWorker::shutdown() {
  playbackActive_.store(false, std::memory_order_release);
  if (audioOutput_) {
    audioOutput_->stop();
    audioOutput_.reset();
  }
  audioBuffer_.close();
}

void QtAudioSinkWorker::onStateChanged(QAudio::State state) {
  if (state == QAudio::IdleState &&
      playbackActive_.load(std::memory_order_acquire) && audioOutput_) {
    OPENAUTO_LOG(debug) << "[QtAudioOutput] Sink entered IdleState (underrun); "
                           "waiting for incoming packets.";
  }
}

QtAudioOutput::QtAudioOutput(uint32_t channelCount, uint32_t sampleSize,
                             uint32_t sampleRate) {
  audioFormat_.setChannelCount(static_cast<int>(channelCount));
  audioFormat_.setSampleRate(static_cast<int>(sampleRate));

  if (sampleSize == 8)
    audioFormat_.setSampleFormat(QAudioFormat::UInt8);
  else if (sampleSize == 16)
    audioFormat_.setSampleFormat(QAudioFormat::Int16);
  else if (sampleSize == 32)
    audioFormat_.setSampleFormat(QAudioFormat::Int32);
  else
    audioFormat_.setSampleFormat(QAudioFormat::Int16);

  const size_t bytesPerSample =
      std::max<size_t>(1, static_cast<size_t>(audioFormat_.bytesPerSample()));
  const size_t frameSize =
      std::max<size_t>(1, bytesPerSample * std::max<uint32_t>(1, channelCount));
  const size_t bytesPerSec =
      frameSize * std::max<uint32_t>(8000, sampleRate);
  // Bounded ~300ms jitter buffer prevents multi-second A/V & track progress drift
  const size_t bufferCapacity =
      std::max<size_t>(16384, (bytesPerSec * 300) / 1000);

  worker_ = new QtAudioSinkWorker(audioFormat_, bufferCapacity, frameSize);
  worker_->moveToThread(&audioThread_);

  connect(this, &QtAudioOutput::startPlayback, worker_,
          &QtAudioSinkWorker::onStartPlayback, Qt::QueuedConnection);
  connect(this, &QtAudioOutput::stopPlayback, worker_,
          &QtAudioSinkWorker::onStopPlayback, Qt::QueuedConnection);

  audioThread_.setObjectName(
      QString("QtAudioOutput_%1Hz").arg(sampleRate));
  audioThread_.start(QThread::InheritPriority);

  QMetaObject::invokeMethod(worker_, "createAudioOutput",
                            Qt::BlockingQueuedConnection);
  audioFormat_ = worker_->audioFormat();
}

QtAudioOutput::~QtAudioOutput() {
  if (worker_ != nullptr) {
    if (audioThread_.isRunning()) {
      QMetaObject::invokeMethod(worker_, "shutdown",
                                Qt::BlockingQueuedConnection);
      worker_->deleteLater();
      audioThread_.quit();
      audioThread_.wait();
    } else {
      delete worker_;
    }
    worker_ = nullptr;
  }
}

bool QtAudioOutput::open() {
  if (worker_ == nullptr) {
    return false;
  }
  bool ok = false;
  QMetaObject::invokeMethod(
      worker_, [this, &ok]() { ok = worker_->openBuffer(); },
      Qt::BlockingQueuedConnection);
  return ok;
}

void QtAudioOutput::write(aasdk::messenger::Timestamp::ValueType,
                          const aasdk::common::DataConstBuffer &buffer) {
  if (worker_ != nullptr) {
    worker_->writeBuffer(buffer);
  }
}

void QtAudioOutput::start() { emit startPlayback(); }

void QtAudioOutput::stop() { emit stopPlayback(); }

// Stop and flush buffer on suspend (matching HUDIY) so stale PCM never desyncs playback
void QtAudioOutput::suspend() { emit stopPlayback(); }

uint32_t QtAudioOutput::getSampleSize() const {
  return static_cast<uint32_t>(audioFormat_.bytesPerSample() * 8);
}

uint32_t QtAudioOutput::getChannelCount() const {
  return static_cast<uint32_t>(audioFormat_.channelCount());
}

uint32_t QtAudioOutput::getSampleRate() const {
  return static_cast<uint32_t>(audioFormat_.sampleRate());
}

} // namespace projection
} // namespace openauto
