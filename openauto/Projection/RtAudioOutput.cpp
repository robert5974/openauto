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

#include "openauto/Projection/RtAudioOutput.hpp"
#include "OpenautoLog.hpp"
#include <algorithm>
#include <cstring>

namespace openauto {
namespace projection {

namespace {
size_t calcFrameSize(uint32_t channelCount, uint32_t sampleSize) {
  return std::max<size_t>(1, static_cast<size_t>(channelCount) *
                                 std::max<size_t>(1, sampleSize / 8));
}

size_t calcAudioBufferCapacity(uint32_t channelCount, uint32_t sampleSize,
                               uint32_t sampleRate) {
  const size_t frameSize = calcFrameSize(channelCount, sampleSize);
  const size_t bytesPerSec = frameSize * std::max<uint32_t>(8000, sampleRate);
  return std::max<size_t>(16384, (bytesPerSec * 300) / 1000);
}
} // namespace

RtAudioOutput::RtAudioOutput(uint32_t channelCount, uint32_t sampleSize,
                             uint32_t sampleRate)
    : channelCount_(channelCount), sampleSize_(sampleSize),
      sampleRate_(sampleRate),
      audioBuffer_(
          calcAudioBufferCapacity(channelCount, sampleSize, sampleRate),
          calcFrameSize(channelCount, sampleSize)) {
  std::vector<RtAudio::Api> apis;
  RtAudio::getCompiledApi(apis);
  dac_ = std::find(apis.begin(), apis.end(), RtAudio::LINUX_PULSE) == apis.end()
             ? std::make_unique<RtAudio>()
             : std::make_unique<RtAudio>(RtAudio::LINUX_PULSE);
}

bool RtAudioOutput::open() {
  std::lock_guard<decltype(mutex_)> lock(mutex_);

  if (dac_->getDeviceCount() > 0) {
    RtAudio::StreamParameters parameters;
    parameters.deviceId = dac_->getDefaultOutputDevice();
    parameters.nChannels = channelCount_;
    parameters.firstChannel = 0;

    RtAudio::StreamOptions streamOptions;
    streamOptions.flags = RTAUDIO_MINIMIZE_LATENCY | RTAUDIO_SCHEDULE_REALTIME;
    uint32_t bufferFrames =
        sampleRate_ == 16000
            ? 1024
            : 2048; // according to the observation of audio packets
    if (dac_->openStream(&parameters, nullptr, RTAUDIO_SINT16, sampleRate_,
                         &bufferFrames, &RtAudioOutput::audioBufferReadHandler,
                         static_cast<void *>(this), &streamOptions) != 0) {
      OPENAUTO_LOG(error) << "[RtAudioOutput] Failed to open audio output: "
                          << dac_->getErrorText();
      return false;
    }
    return audioBuffer_.open(QIODevice::ReadWrite | QIODevice::Unbuffered);
  } else {
    OPENAUTO_LOG(error) << "[RtAudioOutput] No output devices found.";
  }

  return false;
}

void RtAudioOutput::write(aasdk::messenger::Timestamp::ValueType timestamp,
                          const aasdk::common::DataConstBuffer &buffer) {
  (void)timestamp;
  audioBuffer_.write(reinterpret_cast<const char *>(buffer.cdata),
                     static_cast<qint64>(buffer.size));
}

void RtAudioOutput::start() {
  std::lock_guard<decltype(mutex_)> lock(mutex_);

  if (dac_->isStreamOpen() && !dac_->isStreamRunning()) {
    if (dac_->startStream() != 0) {
      OPENAUTO_LOG(error) << "[RtAudioOutput] Failed to start audio output: "
                          << dac_->getErrorText();
    }
  }
}

void RtAudioOutput::stop() {
  std::lock_guard<decltype(mutex_)> lock(mutex_);

  this->doSuspend();
  audioBuffer_.clear();

  if (dac_->isStreamOpen()) {
    dac_->closeStream();
  }
}

void RtAudioOutput::suspend() {
  std::lock_guard<decltype(mutex_)> lock(mutex_);

  this->doSuspend();
  audioBuffer_.clear();
}

uint32_t RtAudioOutput::getSampleSize() const { return sampleSize_; }

uint32_t RtAudioOutput::getChannelCount() const { return channelCount_; }

uint32_t RtAudioOutput::getSampleRate() const { return sampleRate_; }

void RtAudioOutput::doSuspend() {
  if (dac_->isStreamOpen() && dac_->isStreamRunning()) {
    if (dac_->stopStream() != 0) {
      OPENAUTO_LOG(error) << "[RtAudioOutput] Failed to suspend audio output: "
                          << dac_->getErrorText();
    }
  }
}

int RtAudioOutput::audioBufferReadHandler(void *outputBuffer, void *inputBuffer,
                                          unsigned int nBufferFrames,
                                          double streamTime,
                                          RtAudioStreamStatus status,
                                          void *userData) {
  (void)inputBuffer;
  (void)streamTime;
  (void)status;
  RtAudioOutput *self = static_cast<RtAudioOutput *>(userData);

  const auto bufferSize =
      nBufferFrames * (self->sampleSize_ / 8) * self->channelCount_;
  std::memset(outputBuffer, 0, bufferSize);
  self->audioBuffer_.read(reinterpret_cast<char *>(outputBuffer),
                          static_cast<qint64>(bufferSize));
  return 0;
}

} // namespace projection
} // namespace openauto
