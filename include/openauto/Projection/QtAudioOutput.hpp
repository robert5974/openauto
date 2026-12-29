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

#include "IAudioOutput.hpp"
#include "SequentialBuffer.hpp"
#include <QAudioFormat>
#include <QAudioSink>
#include <QMediaDevices>
#include <QThread>
#include <QTimer>
#include <atomic>
#include <cstdint>
#include <memory>

namespace openauto {
namespace projection {

class QtAudioSinkWorker : public QObject {
  Q_OBJECT

public:
  QtAudioSinkWorker(const QAudioFormat &format, size_t bufferCapacity,
                    size_t frameSize, size_t prebufferBytes,
                    int prebufferTimeoutMs);

  QAudioFormat audioFormat() const { return audioFormat_; }
  bool openBuffer();
  void writeBuffer(const aasdk::common::DataConstBuffer &buffer);
  uint64_t beginStart();
  uint64_t beginStop();

public slots:
  void createAudioOutput();
  void onStartPlayback(quint64 generation);
  void onStartSinkNow(quint64 generation);
  void onStopPlayback(quint64 generation);
  void shutdown();

private slots:
  void onStateChanged(QAudio::State state);

private:
  void startSinkInternal();

  QAudioFormat audioFormat_;
  SequentialBuffer audioBuffer_;
  std::unique_ptr<QAudioSink> audioOutput_;
  QTimer *prebufferTimer_ = nullptr;
  size_t prebufferBytes_ = 0;
  int prebufferTimeoutMs_ = 80;
  std::atomic<bool> playbackActive_{false};
  std::atomic<bool> prebuffering_{false};
  std::atomic<uint64_t> streamGeneration_{0};
};

class QtAudioOutput : public QObject, public IAudioOutput {
  Q_OBJECT

public:
  QtAudioOutput(uint32_t channelCount, uint32_t sampleSize,
                uint32_t sampleRate);
  ~QtAudioOutput() override;

  bool open() override;
  void write(aasdk::messenger::Timestamp::ValueType,
             const aasdk::common::DataConstBuffer &buffer) override;
  void start() override;
  void stop() override;
  void suspend() override;
  uint32_t getSampleSize() const override;
  uint32_t getChannelCount() const override;
  uint32_t getSampleRate() const override;

signals:
  void startPlayback(quint64 generation);
  void stopPlayback(quint64 generation);

private:
  QAudioFormat audioFormat_;
  QThread audioThread_;
  QtAudioSinkWorker *worker_ = nullptr;
};

} // namespace projection
} // namespace openauto
