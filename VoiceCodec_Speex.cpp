#include "VoiceCodec_Speex.h"
#include <algorithm>

#define ARRAYSIZE(p) (sizeof(p)/sizeof(p[0]))

const size_t VoiceCodec_Speex::ENCODED_FRAMESIZE[] = {6, 6, 15, 15, 20, 20, 28, 28, 38, 38, 38};

VoiceCodec_Speex::VoiceCodec_Speex(size_t quality) {
	m_encoder = speex_encoder_init(&speex_nb_mode);
	m_decoder = speex_decoder_init(&speex_nb_mode);
	speex_bits_init(&m_bits);

	// Transformation
	quality = (quality - 1) * 2;
	m_encodedBytes = ENCODED_FRAMESIZE[quality];
	speex_encoder_ctl(m_encoder, SPEEX_SET_QUALITY, &quality);

	int postFilter = 1; // Set the perceptual enhancement on, Speex reads a whole int
	speex_decoder_ctl(m_decoder, SPEEX_SET_ENH, &postFilter);

	size_t sampleRate = SAMPLERATE;
	speex_encoder_ctl(m_encoder, SPEEX_SET_SAMPLING_RATE, &sampleRate);
	speex_decoder_ctl(m_decoder, SPEEX_SET_SAMPLING_RATE, &sampleRate);
}

VoiceCodec_Speex::~VoiceCodec_Speex() {
	speex_encoder_destroy(m_encoder);
	speex_encoder_destroy(m_decoder);
	speex_bits_destroy(&m_bits);
}

// We need reset on new client connected?
void VoiceCodec_Speex::ChangeQuality(size_t quality) {
	// Transformation
	quality = (quality - 1) * 2;
	m_encodedBytes = ENCODED_FRAMESIZE[quality];
	speex_encoder_ctl(m_encoder, SPEEX_SET_QUALITY, &quality);
	speex_encoder_ctl(m_encoder, SPEEX_RESET_STATE, nullptr);
}

void VoiceCodec_Speex::ResetState() {
	speex_encoder_ctl(m_encoder, SPEEX_RESET_STATE, nullptr);
	speex_decoder_ctl(m_decoder, SPEEX_RESET_STATE, nullptr);
}

size_t VoiceCodec_Speex::Encode(const int16_t *rawSamples, size_t rawSampleCount, uint8_t *encodedBytes, size_t maxEncodedBytes) {
	if (rawSamples == nullptr) {
		return 0;
	}
	if (rawSampleCount == 0) {
		return 0;
	}
	// TODO: add kick message for this
	if (rawSampleCount % FRAMESIZE != 0) {
		return 0;
	}
	if (encodedBytes == nullptr) {
		return 0;
	}
	if (maxEncodedBytes == 0) {
		return 0;
	}

	size_t encodedBytesCount = 0;
	size_t curRawSample = 0;
	float rawFrame[FRAMESIZE];

	while (rawSampleCount != 0) {
		// TODO: add save for unencoded samples
		if (encodedBytesCount + m_encodedBytes > maxEncodedBytes) {
			return 0;
		}

		for (size_t i = 0; i < ARRAYSIZE(rawFrame); i++) {
			rawFrame[i] = rawSamples[curRawSample];

			curRawSample++;
			rawSampleCount--;
		}

		speex_bits_reset(&m_bits);
		speex_encode(m_encoder, rawFrame, &m_bits);
		encodedBytesCount += speex_bits_write(&m_bits, (char *)&encodedBytes[encodedBytesCount], m_encodedBytes);
	}

	return encodedBytesCount;
}

bool VoiceCodec_Speex::Decode(const uint8_t *encodedBytes, size_t encodedBytesCount, int16_t *rawSamples, size_t maxRawSamples, size_t &rawSampleCount) {
	if (encodedBytesCount % m_encodedBytes != 0) {
		return false;
	}

	size_t curEncodedBytePos = 0;
	float rawFrame[FRAMESIZE];

	while (encodedBytesCount != 0) {
		if (rawSampleCount + ARRAYSIZE(rawFrame) > maxRawSamples) {
			return false;
		}

		// Need speex_bits_reset?
		speex_bits_read_from(&m_bits, (char *)&encodedBytes[curEncodedBytePos], m_encodedBytes);
		if (speex_decode(m_decoder, &m_bits, rawFrame) != 0) {
			return false;
		}

		for (size_t i = 0; i < ARRAYSIZE(rawFrame); i++) {
			// Speex goes beyond 16 bits for a loud microphone, and the cast alone would turn that into a crackle
			rawSamples[rawSampleCount++] = (int16_t)std::max(-32768.0f, std::min(32767.0f, rawFrame[i]));
		}

		encodedBytesCount -= m_encodedBytes;
		curEncodedBytePos += m_encodedBytes;
	}

	return true;
}