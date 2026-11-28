/* Relay FLV from a fifo to an RTMP(S) publish URL read from a private file.
 * argv contains only the relay binary, the url file path, and the fifo path. */
#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include <libavformat/avformat.h>

static volatile sig_atomic_t stop_requested;

static void on_signal(int signo) {
  (void)signo;
  stop_requested = 1;
}

static char *read_publish_url(const char *path) {
  FILE *f = fopen(path, "r");
  if (!f)
    return NULL;
  char buf[4096];
  if (!fgets(buf, sizeof buf, f)) {
    fclose(f);
    return NULL;
  }
  fclose(f);
  size_t len = strlen(buf);
  while (len > 0 && (buf[len - 1] == '\n' || buf[len - 1] == '\r' || buf[len - 1] == ' '))
    buf[--len] = '\0';
  if (len == 0)
    return NULL;
  return strdup(buf);
}

int main(int argc, char **argv) {
  if (argc != 3) {
    fprintf(stderr, "usage: %s <publish-url-file> <flv-fifo>\n", argv[0]);
    return 2;
  }

  const char *url_file = argv[1];
  const char *fifo_path = argv[2];

  signal(SIGINT, on_signal);
  signal(SIGTERM, on_signal);

  char *publish_url = read_publish_url(url_file);
  if (!publish_url) {
    fprintf(stderr, "rtmp-relay: could not read publish URL from %s\n", url_file);
    return 1;
  }

  AVFormatContext *in_ctx = NULL;
  AVFormatContext *out_ctx = NULL;
  int *stream_map = NULL;
  int ret = 0;

  if ((ret = avformat_open_input(&in_ctx, fifo_path, NULL, NULL)) < 0 ||
      (ret = avformat_find_stream_info(in_ctx, NULL)) < 0) {
    fprintf(stderr, "rtmp-relay: could not open input fifo %s\n", fifo_path);
    free(publish_url);
    return 1;
  }

  if ((ret = avformat_alloc_output_context2(&out_ctx, NULL, "flv", publish_url)) < 0 || !out_ctx) {
    fprintf(stderr, "rtmp-relay: could not allocate output context\n");
    goto cleanup;
  }

  stream_map = calloc(in_ctx->nb_streams, sizeof *stream_map);
  if (!stream_map) {
    ret = AVERROR(ENOMEM);
    goto cleanup;
  }
  for (unsigned i = 0; i < in_ctx->nb_streams; ++i) {
    AVStream *in_stream = in_ctx->streams[i];
    if (in_stream->codecpar->codec_type != AVMEDIA_TYPE_VIDEO &&
        in_stream->codecpar->codec_type != AVMEDIA_TYPE_AUDIO) {
      stream_map[i] = -1;
      continue;
    }
    AVStream *out_stream = avformat_new_stream(out_ctx, NULL);
    if (!out_stream) {
      fprintf(stderr, "rtmp-relay: could not create output stream\n");
      ret = AVERROR(ENOMEM);
      free(stream_map);
      stream_map = NULL;
      goto cleanup;
    }
    if ((ret = avcodec_parameters_copy(out_stream->codecpar, in_stream->codecpar)) < 0) {
      fprintf(stderr, "rtmp-relay: could not copy codec parameters\n");
      free(stream_map);
      stream_map = NULL;
      goto cleanup;
    }
    out_stream->codecpar->codec_tag = 0;
    out_stream->time_base = in_stream->time_base;
    stream_map[i] = (int)out_stream->index;
  }

  if (!(out_ctx->oformat->flags & AVFMT_NOFILE)) {
    if ((ret = avio_open(&out_ctx->pb, publish_url, AVIO_FLAG_WRITE)) < 0) {
      fprintf(stderr, "rtmp-relay: could not open publish destination\n");
      goto cleanup;
    }
  }

  if ((ret = avformat_write_header(out_ctx, NULL)) < 0) {
    fprintf(stderr, "rtmp-relay: could not write output header\n");
    goto cleanup;
  }

  AVPacket pkt;
  while (!stop_requested) {
    if ((ret = av_read_frame(in_ctx, &pkt)) < 0) {
      if (ret == AVERROR_EOF)
        ret = 0;
      break;
    }

    int out_index = stream_map[pkt.stream_index];
    if (out_index < 0) {
      av_packet_unref(&pkt);
      continue;
    }
    av_packet_rescale_ts(&pkt, in_ctx->streams[pkt.stream_index]->time_base,
                         out_ctx->streams[out_index]->time_base);
    pkt.stream_index = out_index;

    if ((ret = av_interleaved_write_frame(out_ctx, &pkt)) < 0) {
      av_packet_unref(&pkt);
      break;
    }
    av_packet_unref(&pkt);
  }

  av_write_trailer(out_ctx);
  free(stream_map);
  stream_map = NULL;

cleanup:
  free(stream_map);
  if (out_ctx) {
    if (!(out_ctx->oformat->flags & AVFMT_NOFILE) && out_ctx->pb)
      avio_closep(&out_ctx->pb);
    avformat_free_context(out_ctx);
  }
  if (in_ctx)
    avformat_close_input(&in_ctx);
  free(publish_url);
  return ret < 0 ? 1 : 0;
}