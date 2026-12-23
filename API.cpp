#include "API.h"
#include <extdll.h>
#include <meta_api.h>
#include "Main.h"
#include <EngineUTIL.h>
#include <memory>
#include "VoiceCodecs/SILK/SKP_Silk_SigProc_FIX.h"
#include <string>

Event<size_t> g_OnClientStartSpeak;
Event<size_t> g_OnClientStopSpeak;

VoiceTranscoderAPI g_voiceTranscoderAPI;

size_t VoiceTranscoderAPI::MajorVersion() {
	return VOICETRANSCODER_API_VERSION_MAJOR;
}

size_t VoiceTranscoderAPI::MinorVersion() {
	return VOICETRANSCODER_API_VERSION_MINOR;
}

bool VoiceTranscoderAPI::IsClientSpeaking(size_t clientIndex) {
	if (clientIndex < 1 || clientIndex > gpGlobals->maxClients) {
		return false;
	}

	client_t *pClient = EngineUTIL::GetClientByIndex(clientIndex);
	if (!pClient->m_fActive) {
		return false;
	}

	return g_clientData[clientIndex - 1].IsSpeaking;
}

IEvent<size_t> &VoiceTranscoderAPI::OnClientStartSpeak() {
	return g_OnClientStartSpeak;
}

IEvent<size_t> &VoiceTranscoderAPI::OnClientStopSpeak() {
	return g_OnClientStopSpeak;
}

void VoiceTranscoderAPI::MuteClient(size_t clientIndex) {
	if (clientIndex < 1 || clientIndex > gpGlobals->maxClients) {
		return;
	}

	g_clientData[clientIndex - 1].IsMuted = true;
}

void VoiceTranscoderAPI::UnmuteClient(size_t clientIndex) {
	if (clientIndex < 1 || clientIndex > gpGlobals->maxClients) {
		return;
	}

	g_clientData[clientIndex - 1].IsMuted = false;
}

bool VoiceTranscoderAPI::IsClientMuted(size_t clientIndex) {
	if (clientIndex < 1 || clientIndex > gpGlobals->maxClients) {
		return false;
	}

	return g_clientData[clientIndex - 1].IsMuted;
}

// Finds the sound in a WAV file. Returns what is wrong with the file, or an empty string if it can be played.
// The sizes in the file can be wrong: nothing is searched, read or allocated past the end of the file
static std::string ReadWav(FILE *file, uint32_t &sampleRate, uint16_t &bitDepth, std::unique_ptr<uint8_t[]> &data, uint32_t &dataSize) {
	uint8_t riff[12];
	if (fread(riff, sizeof(riff), 1, file) != 1 || memcmp(riff, "RIFF", 4) != 0 || memcmp(&riff[8], "WAVE", 4) != 0) {
		return "it is not a WAV file";
	}

	fseek(file, 0, SEEK_END);
	long fileSize = ftell(file);
	if (fileSize < long(sizeof(riff)) || fseek(file, sizeof(riff), SEEK_SET) != 0) {
		return "it cannot be read";
	}

	bool hasFormat = false;
	uint32_t remaining = uint32_t(fileSize) - sizeof(riff);
	while (true) {
		struct {
			char Id[4];
			uint32_t Size;
		} chunk;
		if (remaining < sizeof(chunk) || fread(&chunk, sizeof(chunk), 1, file) != 1) {
			return hasFormat ? "it has no data chunk" : "it has no fmt chunk";
		}
		remaining -= sizeof(chunk);

		uint32_t readSize = 0;
		if (memcmp(chunk.Id, "fmt ", 4) == 0 && !hasFormat) {
			// Format tag, channels, sample rate, bytes per second, block size, bits per sample.
			// The extensible format goes on, and the real format tag is in its bytes 24 and 25
			const uint16_t FORMAT_PCM = 1, FORMAT_EXTENSIBLE = 0xFFFE;
			uint8_t format[26];
			readSize = min(min(chunk.Size, remaining), uint32_t(sizeof(format)));
			if (readSize < 16 || fread(format, readSize, 1, file) != 1) {
				return "its fmt chunk is cut short";
			}

			uint16_t formatTag = *(uint16_t *)&format[0];
			if (formatTag == FORMAT_EXTENSIBLE) {
				if (readSize < sizeof(format)) {
					return "its fmt chunk is cut short";
				}
				formatTag = *(uint16_t *)&format[24];
			}
			if (formatTag != FORMAT_PCM) {
				return "its format is " + std::to_string(formatTag) + ", only 1 (PCM) can be played";
			}

			bitDepth = *(uint16_t *)&format[14];
			if (bitDepth != 8 && bitDepth != 16) {
				return "it has " + std::to_string(bitDepth) + " bits per sample, only 8 and 16 can be played";
			}

			sampleRate = *(uint32_t *)&format[4];
			SKP_Silk_resampler_state_struct resamplerState;
			if (SKP_Silk_resampler_init(&resamplerState, sampleRate, 8000) != 0 || SKP_Silk_resampler_init(&resamplerState, sampleRate, 16000) != 0) {
				return "its sample rate of " + std::to_string(sampleRate) + " Hz cannot be converted";
			}
			hasFormat = true;
		} else if (memcmp(chunk.Id, "data", 4) == 0) {
			if (!hasFormat) {
				return "it has no fmt chunk before the data chunk";
			}

			dataSize = min(chunk.Size, remaining);
			data = std::make_unique<uint8_t[]>(dataSize);
			dataSize = fread(data.get(), 1, dataSize, file);
			if (dataSize < bitDepth / 8u) {
				return "it has no samples";
			}
			return "";
		}

		// A chunk of an odd size is followed by one more byte
		uint64_t paddedSize = uint64_t(chunk.Size) + chunk.Size % 2;
		if (paddedSize >= remaining) {
			remaining = 0;
			continue;
		}
		if (paddedSize != readSize) {
			fseek(file, long(paddedSize - readSize), SEEK_CUR);
		}
		remaining -= uint32_t(paddedSize);
	}
}

// At an uncommon sample rate the SILK resampler rounds the sample count up in every batch of its input, not once at the end.
// So it writes more samples than the length of the sound gives, and its output needs this many samples of room after them
size_t GetResamplerRoom(size_t inSampleCount) {
	return inSampleCount / 80 + 16;
}

void VoiceTranscoderAPI::PlaySound(size_t receiverClientIndex, const char *soundFilePath) {
	if (receiverClientIndex > gpGlobals->maxClients) {
		return;
	}

	client_t *client = nullptr;
	if (receiverClientIndex != 0) {
		client = EngineUTIL::GetClientByIndex(receiverClientIndex);

		if (!client->m_fSpawned)
			return;
	}

	auto gamedirAbsPath = std::string(GET_GAME_INFO(PLID, GINFO_GAMEDIR));
	auto file = fopen((gamedirAbsPath + "/" + soundFilePath).c_str(), "rb");
	if (file == nullptr)
		return;

	uint32_t inSampleRate, inDataSize;
	uint16_t inBitDepth;
	std::unique_ptr<uint8_t[]> inData;
	std::string error = ReadWav(file, inSampleRate, inBitDepth, inData, inDataSize);
	fclose(file);
	if (!error.empty()) {
		LOG_MESSAGE(PLID, "Skipped the sound %s: %s", soundFilePath, error.c_str());
		return;
	}

	size_t inSampleCount;
	std::unique_ptr<int16_t[]> inSamples;
	if (inBitDepth == 8) {
		inSampleCount = inDataSize;
		inSamples = std::make_unique<int16_t[]>(inDataSize);

		for (size_t i = 0; i < inSampleCount; i++) {
			inSamples[i] = int16_t(*(int8_t *)&inData[i] - 128) * 256;
		}

		inData.reset();
	} else {
		inSampleCount = inDataSize / sizeof(int16_t);
		inSamples = std::unique_ptr<int16_t[]>((int16_t *)inData.release());
	}

	playSound_t playSound;
	playSound.receiver = client;
	playSound.currentSample = 0;
	playSound.PlayedNewEncodedSampleCount = 0;
	playSound.NewEncodedDataSendTime = (playSound.OldEncodedDataSendTime = steady_clock::now());
	playSound.oldCodec = std::make_unique<VoiceCodec_Speex>(g_oldVoiceQuality);
	playSound.newCodec = std::make_unique<VoiceCodec_SILK>(10);

	{
		size_t outSampleRate = 8000;
		size_t outSampleCount = size_t(ceil(double(inSampleCount) * (double(outSampleRate) / double(inSampleRate))));
		playSound.samples8k.resize(outSampleCount + GetResamplerRoom(inSampleCount));

		SKP_Silk_resampler_state_struct resamplerState;
		SKP_Silk_resampler_init(&resamplerState, inSampleRate, outSampleRate);
		SKP_Silk_resampler(&resamplerState, playSound.samples8k.data(), inSamples.get(), inSampleCount);
		playSound.samples8k.resize(outSampleCount);
	}
	{
		// TODO: we need to choose optimal samplerate for steam
		size_t outSampleRate = 16000;
		size_t outSampleCount = size_t(ceil(double(inSampleCount) * (double(outSampleRate) / double(inSampleRate))));
		playSound.samples16k.resize(outSampleCount + GetResamplerRoom(inSampleCount));

		SKP_Silk_resampler_state_struct resamplerState;
		SKP_Silk_resampler_init(&resamplerState, inSampleRate, outSampleRate);
		SKP_Silk_resampler(&resamplerState, playSound.samples16k.data(), inSamples.get(), inSampleCount);
		playSound.samples16k.resize(outSampleCount);
	}

	g_playSounds.push_back(std::move(playSound));
}

void VoiceTranscoderAPI::BlockClient(size_t clientIndex) {
	if (clientIndex < 1 || clientIndex > gpGlobals->maxClients) {
		return;
	}

	g_clientData[clientIndex - 1].IsBlocked = true;
}

void VoiceTranscoderAPI::UnblockClient(size_t clientIndex) {
	if (clientIndex < 1 || clientIndex > gpGlobals->maxClients) {
		return;
	}

	g_clientData[clientIndex - 1].IsBlocked = false;
}

bool VoiceTranscoderAPI::IsClientBlocked(size_t clientIndex) {
	if (clientIndex < 1 || clientIndex > gpGlobals->maxClients) {
		return false;
	}

	return g_clientData[clientIndex - 1].IsBlocked;
}