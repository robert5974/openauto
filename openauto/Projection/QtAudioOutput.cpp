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
                                     size_t bufferCapacity, size_t frameSize,
                                     size_t prebufferBytes,
                                     int prebufferTimeoutMs)
    : QObject(nullptr), audioFormat_(format),
      audioBuffer_(bufferCapacity, frameSize), prebufferBytes_(prebufferBytes),
      prebufferTimeoutMs_(prebufferTimeoutMs) {}

void QtAudioSinkWorker::createAudioOutput() {
  if (!prebufferTimer_) {
    prebufferTimer_ = new QTimer(this);
    prebufferTimer_->setSingleShot(true);
    connect(prebufferTimer_, &QTimer::timeout, this, [this]() {
      if (playbackActive_.load(std::memory_order_acquire) &&
          prebuffering_.exchange(false, std::memory_order_acq_rel)) {
        startSinkInternal();
      }
    });
  }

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

  // ~200ms sink buffer for media (48kHz) rides through 60fps Wi-Fi video bursts;
  // ~100ms for 16kHz speech/system keeps prompts responsive.
  const qint64 bytesPerSec = audioFormat_.bytesForDuration(1000000);
  const int targetMs = (audioFormat_.sampleRate() >= 44100) ? 200 : 100;
  const qint64 minBytes = (audioFormat_.sampleRate() >= 44100) ? 16384 : 8192;
  const qint64 sinkBufferBytes =
      std::max<qint64>(minBytes, (bytesPerSec * targetMs) / 1000);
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

uint64_t QtAudioSinkWorker::beginStart() {
  const uint64_t gen =
      streamGeneration_.fetch_add(1, std::memory_order_acq_rel) + 1;
  playbackActive_.store(true, std::memory_order_release);
  prebuffering_.store(prebufferBytes_ > 0, std::memory_order_release);
  return gen;
}

uint64_t QtAudioSinkWorker::beginStop() {
  const uint64_t gen =
      streamGeneration_.fetch_add(1, std::memory_order_acq_rel) + 1;
  playbackActive_.store(false, std::memory_order_release);
  prebuffering_.store(false, std::memory_order_release);
  // Clear synchronously BEFORE any new song packets can arrive from asio strand
  audioBuffer_.clear();
  return gen;
}

void QtAudioSinkWorker::writeBuffer(
    const aasdk::common::DataConstBuffer &buffer) {
  if (buffer.cdata == nullptr || buffer.size == 0) {
    return;
  }
  audioBuffer_.write(reinterpret_cast<const char *>(buffer.cdata),
                     static_cast<qint64>(buffer.size));

  if (playbackActive_.load(std::memory_order_acquire) &&
      prebuffering_.load(std::memory_order_acquire) &&
      audioBuffer_.bufferedBytes() >= prebufferBytes_) {
    if (prebuffering_.exchange(false, std::memory_order_acq_rel)) {
      const uint64_t gen = streamGeneration_.load(std::memory_order_acquire);
      QMetaObject::invokeMethod(this, "onStartSinkNow", Qt::QueuedConnection,
                                Q_ARG(quint64, gen));
    }
  }
}

void QtAudioSinkWorker::startSinkInternal() {
  if (prebufferTimer_) {
    prebufferTimer_->stop();
  }
  if (!playbackActive_.load(std::memory_order_acquire)) {
    return;
  }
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
  } else if (audioBuffer_.bufferedBytes() > 0) {
    audioBuffer_.notifyReadyRead();
  }
}

void QtAudioSinkWorker::onStartPlayback(quint64 generation) {
  if (generation != streamGeneration_.load(std::memory_order_acquire)) {
    return;
  }

  if (!audioOutput_) {
    createAudioOutput();
  }
  if (!audioOutput_) {
    return;
  }
  if (!audioBuffer_.isOpen()) {
    audioBuffer_.open(QIODevice::ReadWrite | QIODevice::Unbuffered);
  }

  if (!prebuffering_.load(std::memory_order_acquire) ||
      audioBuffer_.bufferedBytes() >= prebufferBytes_) {
    prebuffering_.store(false, std::memory_order_release);
    startSinkInternal();
  } else if (prebufferTimer_) {
    prebufferTimer_->start(prebufferTimeoutMs_);
  }
}

void QtAudioSinkWorker::onStartSinkNow(quint64 generation) {
  if (generation != streamGeneration_.load(std::memory_order_acquire)) {
    return;
  }
  startSinkInternal();
}

void QtAudioSinkWorker::onStopPlayback(quint64 generation) {
  // Never stop or wipe the buffer if a newer start() already arrived
  if (generation != streamGeneration_.load(std::memory_order_acquire)) {
    return;
  }

  if (prebufferTimer_) {
    prebufferTimer_->stop();
  }
  if (audioOutput_ && audioOutput_->state() != QAudio::StoppedState) {
    audioOutput_->stop();
  }
  audioBuffer_.clear();
}

void QtAudioSinkWorker::shutdown() {
  streamGeneration_.fetch_add(1, std::memory_order_acq_rel);
  playbackActive_.store(false, std::memory_order_release);
  prebuffering_.store(false, std::memory_order_release);
  if (prebufferTimer_) {
    prebufferTimer_->stop();
  }
  if (audioOutput_) {
    audioOutput_->stop();
    audioOutput_.reset();
  }
  audioBuffer_.close();
}

void QtAudioSinkWorker::onStateChanged(QAudio::State state) {
  if (state == QAudio::IdleState &&
      playbackActive_.load(std::memory_order_acquire) &&
      !prebuffering_.load(std::memory_order_acquire) && audioOutput_) {
    if (audioBuffer_.bufferedBytes() > 0) {
      audioBuffer_.notifyReadyRead();
    } else {
      OPENAUTO_LOG(debug) << "[QtAudioOutput] Sink entered IdleState (underrun); "
                             "waiting for incoming packets.";
    }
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
  // Bounded ~800ms jitter buffer absorbs track-start & Wi-Fi bursts without dropping opening audio
  const size_t bufferCapacity =
      std::max<size_t>(32768, (bytesPerSec * 800) / 1000);
  // Pre-buffer 60ms for media (48kHz) / 20ms for speech & chimes (16kHz) before starting sink
  const size_t prebufferMs = (sampleRate >= 44100) ? 60 : 20;
  const int prebufferTimeoutMs = (sampleRate >= 44100) ? 100 : 40;
  const size_t prebufferBytes =
      ((bytesPerSec * prebufferMs / 1000) / frameSize) * frameSize;

  worker_ = new QtAudioSinkWorker(audioFormat_, bufferCapacity, frameSize,
                                  prebufferBytes, prebufferTimeoutMs);
  worker_->moveToThread(&audioThread_);

  connect(this, &QtAudioOutput::startPlayback, worker_,
          &QtAudioSinkWorker::onStartPlayback, Qt::QueuedConnection);
  connect(this, &QtAudioOutput::stopPlayback, worker_,
          &QtAudioSinkWorker::onStopPlayback, Qt::QueuedConnection);

  audioThread_.setObjectName(
      QString("QtAudioOutput_%1Hz").arg(sampleRate));
  audioThread_.start(QThread::HighPriority);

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

void QtAudioOutput::start() {
  if (worker_ != nullptr) {
    emit startPlayback(worker_->beginStart());
  }
}

void QtAudioOutput::stop() {
  if (worker_ != nullptr) {
    emit stopPlayback(worker_->beginStop());
  }
}

// Stop and flush synchronously on suspend (generation-guarded) so stale PCM never desyncs playback
void QtAudioOutput::suspend() {
  if (worker_ != nullptr) {
    emit stopPlayback(worker_->beginStop());
  }
}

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
