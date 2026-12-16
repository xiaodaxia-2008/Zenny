/*
 * Thin C bridge over the sherpa-onnx C API.
 *
 * The C API's configuration structs are deeply nested and change between
 * releases; writing their layout by hand in Rust would be fragile. This shim
 * includes the real header, lets the C compiler lay the structs out, and
 * exposes only the few calls the Rust side needs.
 */

#include "sherpa-onnx/c-api/c-api.h"

#include <stdlib.h>
#include <string.h>

static char *copy_string(const char *text)
{
    if (!text) {
        return NULL;
    }
    const size_t size = strlen(text) + 1;
    char *copy = (char *)malloc(size);
    if (copy) {
        memcpy(copy, text, size);
    }
    return copy;
}

/* Creates an offline SenseVoice recognizer, or NULL on failure. */
void *zenny_sensevoice_create(const char *model, const char *tokens,
                              const char *language, int use_itn, int threads,
                              int sample_rate, int feature_dim)
{
    SherpaOnnxOfflineRecognizerConfig config;
    memset(&config, 0, sizeof(config));
    config.feat_config.sample_rate = sample_rate;
    config.feat_config.feature_dim = feature_dim;
    config.model_config.sense_voice.model = model;
    config.model_config.sense_voice.language = language;
    config.model_config.sense_voice.use_itn = use_itn;
    config.model_config.tokens = tokens;
    config.model_config.provider = "cpu";
    config.model_config.num_threads = threads;
    config.decoding_method = "greedy_search";
    config.max_active_paths = 4;
    return (void *)SherpaOnnxCreateOfflineRecognizer(&config);
}

void zenny_sensevoice_destroy(void *recognizer)
{
    SherpaOnnxDestroyOfflineRecognizer(
        (const SherpaOnnxOfflineRecognizer *)recognizer);
}

/*
 * Transcribes mono float samples. Returns a malloc'd string the caller frees
 * with zenny_free_text, or NULL when the recognizer produced no result.
 */
char *zenny_sensevoice_transcribe(void *recognizer, const float *samples,
                                  int count, int sample_rate)
{
    const SherpaOnnxOfflineRecognizer *offline =
        (const SherpaOnnxOfflineRecognizer *)recognizer;
    const SherpaOnnxOfflineStream *stream = SherpaOnnxCreateOfflineStream(offline);
    if (!stream) {
        return NULL;
    }
    SherpaOnnxAcceptWaveformOffline(stream, sample_rate, samples, count);
    SherpaOnnxDecodeOfflineStream(offline, stream);
    const SherpaOnnxOfflineRecognizerResult *result =
        SherpaOnnxGetOfflineStreamResult(stream);
    char *text = result ? copy_string(result->text) : NULL;
    if (result) {
        SherpaOnnxDestroyOfflineRecognizerResult(result);
    }
    SherpaOnnxDestroyOfflineStream(stream);
    return text;
}

void zenny_free_text(char *text)
{
    free(text);
}

/* ---- speaker embedding ---- */

void *zenny_speaker_create(const char *model, int threads)
{
    SherpaOnnxSpeakerEmbeddingExtractorConfig config;
    memset(&config, 0, sizeof(config));
    config.model = model;
    config.num_threads = threads > 0 ? threads : 1;
    config.provider = "cpu";
    return (void *)SherpaOnnxCreateSpeakerEmbeddingExtractor(&config);
}

void zenny_speaker_destroy(void *extractor)
{
    SherpaOnnxDestroySpeakerEmbeddingExtractor(
        (const SherpaOnnxSpeakerEmbeddingExtractor *)extractor);
}

int zenny_speaker_dim(void *extractor)
{
    return SherpaOnnxSpeakerEmbeddingExtractorDim(
        (const SherpaOnnxSpeakerEmbeddingExtractor *)extractor);
}

/* Copies the embedding into `out`; returns the number of floats written. */
int zenny_speaker_extract(void *extractor, const float *samples, int count,
                         int sample_rate, float *out, int out_size)
{
    const SherpaOnnxSpeakerEmbeddingExtractor *handle =
        (const SherpaOnnxSpeakerEmbeddingExtractor *)extractor;
    const SherpaOnnxOnlineStream *stream =
        SherpaOnnxSpeakerEmbeddingExtractorCreateStream(handle);
    if (!stream) {
        return 0;
    }
    SherpaOnnxOnlineStreamAcceptWaveform(stream, sample_rate, samples, count);
    SherpaOnnxOnlineStreamInputFinished(stream);
    int written = 0;
    if (SherpaOnnxSpeakerEmbeddingExtractorIsReady(handle, stream)) {
        const float *embedding =
            SherpaOnnxSpeakerEmbeddingExtractorComputeEmbedding(handle, stream);
        if (embedding) {
            const int dimension = zenny_speaker_dim(extractor);
            written = dimension < out_size ? dimension : out_size;
            memcpy(out, embedding, sizeof(float) * (size_t)written);
            SherpaOnnxSpeakerEmbeddingExtractorDestroyEmbedding(embedding);
        }
    }
    SherpaOnnxDestroyOnlineStream(stream);
    return written;
}

void *zenny_speaker_manager_create(int dimension)
{
    return (void *)SherpaOnnxCreateSpeakerEmbeddingManager(dimension);
}

void zenny_speaker_manager_destroy(void *manager)
{
    SherpaOnnxDestroySpeakerEmbeddingManager(
        (const SherpaOnnxSpeakerEmbeddingManager *)manager);
}

int zenny_speaker_manager_add(void *manager, const char *name,
                              const float *embedding)
{
    return SherpaOnnxSpeakerEmbeddingManagerAdd(
               (const SherpaOnnxSpeakerEmbeddingManager *)manager, name,
               embedding) != 0;
}

/* Copies the matching speaker name into `out`; returns 1 when found. */
int zenny_speaker_manager_search(void *manager, const float *embedding,
                                 float threshold, char *out, int out_size)
{
    const char *name = SherpaOnnxSpeakerEmbeddingManagerSearch(
        (const SherpaOnnxSpeakerEmbeddingManager *)manager, embedding,
        threshold);
    if (!name) {
        return 0;
    }
    const int length = (int)strlen(name);
    const int copied = length < out_size - 1 ? length : out_size - 1;
    memcpy(out, name, (size_t)copied);
    out[copied] = '\0';
    SherpaOnnxSpeakerEmbeddingManagerFreeSearch(name);
    return 1;
}

/* ---- online (streaming) ASR ---- */

void *zenny_online_paraformer_create(const char *encoder, const char *decoder,
                                     const char *tokens, int threads,
                                     int sample_rate, int feature_dim,
                                     const char *modeling_unit)
{
    SherpaOnnxOnlineRecognizerConfig config;
    memset(&config, 0, sizeof(config));
    config.feat_config.sample_rate = sample_rate;
    config.feat_config.feature_dim = feature_dim;
    config.model_config.paraformer.encoder = encoder;
    config.model_config.paraformer.decoder = decoder;
    config.model_config.tokens = tokens;
    config.model_config.provider = "cpu";
    config.model_config.num_threads = threads;
    config.model_config.modeling_unit = modeling_unit;
    config.decoding_method = "greedy_search";
    config.max_active_paths = 4;
    return (void *)SherpaOnnxCreateOnlineRecognizer(&config);
}

void zenny_online_destroy(void *recognizer)
{
    SherpaOnnxDestroyOnlineRecognizer(
        (const SherpaOnnxOnlineRecognizer *)recognizer);
}

void *zenny_online_stream_create(void *recognizer)
{
    return (void *)SherpaOnnxCreateOnlineStream(
        (const SherpaOnnxOnlineRecognizer *)recognizer);
}

void zenny_online_stream_destroy(void *stream)
{
    SherpaOnnxDestroyOnlineStream((const SherpaOnnxOnlineStream *)stream);
}

void zenny_online_accept(void *stream, const float *samples, int count,
                         int sample_rate)
{
    SherpaOnnxOnlineStreamAcceptWaveform(
        (const SherpaOnnxOnlineStream *)stream, sample_rate, samples, count);
}

int zenny_online_ready(void *recognizer, void *stream)
{
    return SherpaOnnxIsOnlineStreamReady(
        (const SherpaOnnxOnlineRecognizer *)recognizer,
        (const SherpaOnnxOnlineStream *)stream);
}

void zenny_online_decode(void *recognizer, void *stream)
{
    SherpaOnnxDecodeOnlineStream(
        (const SherpaOnnxOnlineRecognizer *)recognizer,
        (const SherpaOnnxOnlineStream *)stream);
}

char *zenny_online_result(void *recognizer, void *stream)
{
    const SherpaOnnxOnlineRecognizerResult *result =
        SherpaOnnxGetOnlineStreamResult(
            (const SherpaOnnxOnlineRecognizer *)recognizer,
            (const SherpaOnnxOnlineStream *)stream);
    char *text = result ? copy_string(result->text) : NULL;
    if (result) {
        SherpaOnnxDestroyOnlineRecognizerResult(result);
    }
    return text;
}

void zenny_online_input_finished(void *stream)
{
    SherpaOnnxOnlineStreamInputFinished((const SherpaOnnxOnlineStream *)stream);
}

/* ---- offline TTS (Melo) ---- */

void *zenny_tts_create(const char *model, const char *tokens,
                       const char *lexicon, const char *rule_fsts, int threads)
{
    SherpaOnnxOfflineTtsConfig config;
    memset(&config, 0, sizeof(config));
    config.model.vits.model = model;
    config.model.vits.tokens = tokens;
    config.model.vits.lexicon = lexicon;
    config.model.num_threads = threads;
    config.model.provider = "cpu";
    config.rule_fsts = rule_fsts;
    config.max_num_sentences = 1;
    config.silence_scale = 0.2f;
    return (void *)SherpaOnnxCreateOfflineTts(&config);
}

void zenny_tts_destroy(void *tts)
{
    SherpaOnnxDestroyOfflineTts((const SherpaOnnxOfflineTts *)tts);
}

/*
 * Generates speech and returns a malloc'd mono float buffer (freed with
 * zenny_tts_free_audio), or NULL on failure.
 */
float *zenny_tts_generate(void *tts, const char *text, float speed,
                         float silence_scale, int *out_count,
                         int *out_sample_rate)
{
    SherpaOnnxGenerationConfig config;
    memset(&config, 0, sizeof(config));
    config.sid = 0;
    config.speed = speed;
    config.silence_scale = silence_scale;
    const SherpaOnnxGeneratedAudio *audio =
        SherpaOnnxOfflineTtsGenerateWithConfig(
            (const SherpaOnnxOfflineTts *)tts, text, &config, NULL, NULL);
    if (!audio || audio->n <= 0 || audio->sample_rate <= 0) {
        if (audio) {
            SherpaOnnxDestroyOfflineTtsGeneratedAudio(audio);
        }
        return NULL;
    }
    float *copy = (float *)malloc(sizeof(float) * (size_t)audio->n);
    if (copy) {
        memcpy(copy, audio->samples, sizeof(float) * (size_t)audio->n);
        *out_count = audio->n;
        *out_sample_rate = audio->sample_rate;
    }
    SherpaOnnxDestroyOfflineTtsGeneratedAudio(audio);
    return copy;
}

void zenny_tts_free_audio(float *samples)
{
    free(samples);
}

/* --- keyword spotting (wake word) --------------------------------------- */

/* Creates a transducer keyword spotter; `keywords` is the rule buffer. */
void *zenny_keyword_spotter_create(const char *encoder, const char *decoder,
                                   const char *joiner, const char *tokens,
                                   const char *keywords, int threads)
{
    SherpaOnnxKeywordSpotterConfig config;
    memset(&config, 0, sizeof(config));
    config.feat_config.sample_rate = 16000;
    config.feat_config.feature_dim = 80;
    config.model_config.transducer.encoder = encoder;
    config.model_config.transducer.decoder = decoder;
    config.model_config.transducer.joiner = joiner;
    config.model_config.tokens = tokens;
    config.model_config.num_threads = threads;
    config.model_config.provider = "cpu";
    config.max_active_paths = 4;
    config.num_trailing_blanks = 1;
    config.keywords_score = 3.0f;
    config.keywords_threshold = 0.1f;
    config.keywords_buf = keywords;
    config.keywords_buf_size = (int32_t)strlen(keywords);
    return (void *)SherpaOnnxCreateKeywordSpotter(&config);
}

void zenny_keyword_spotter_destroy(void *spotter)
{
    SherpaOnnxDestroyKeywordSpotter(
        (const SherpaOnnxKeywordSpotter *)spotter);
}

void *zenny_keyword_stream_create(void *spotter)
{
    return (void *)SherpaOnnxCreateKeywordStream(
        (const SherpaOnnxKeywordSpotter *)spotter);
}

void zenny_keyword_stream_destroy(void *stream)
{
    SherpaOnnxDestroyOnlineStream((const SherpaOnnxOnlineStream *)stream);
}

void zenny_keyword_stream_accept(void *stream, const float *samples,
                                 int count, int sample_rate)
{
    SherpaOnnxOnlineStreamAcceptWaveform(
        (const SherpaOnnxOnlineStream *)stream, sample_rate, samples, count);
}

int zenny_keyword_stream_ready(void *spotter, void *stream)
{
    return SherpaOnnxIsKeywordStreamReady(
        (const SherpaOnnxKeywordSpotter *)spotter,
        (const SherpaOnnxOnlineStream *)stream);
}

void zenny_keyword_stream_decode(void *spotter, void *stream)
{
    SherpaOnnxDecodeKeywordStream((const SherpaOnnxKeywordSpotter *)spotter,
                                  (const SherpaOnnxOnlineStream *)stream);
}

/* Returns a malloc'd copy of the detected keyword (freed with
 * zenny_free_text), or NULL when nothing was detected. */
char *zenny_keyword_result(void *spotter, void *stream)
{
    const SherpaOnnxKeywordResult *result =
        SherpaOnnxGetKeywordResult((const SherpaOnnxKeywordSpotter *)spotter,
                                   (const SherpaOnnxOnlineStream *)stream);
    if (!result) {
        return NULL;
    }
    char *keyword = copy_string(result->keyword);
    SherpaOnnxDestroyKeywordResult(result);
    return keyword;
}

void zenny_keyword_stream_reset(void *spotter, void *stream)
{
    SherpaOnnxResetKeywordStream((const SherpaOnnxKeywordSpotter *)spotter,
                                 (const SherpaOnnxOnlineStream *)stream);
}
