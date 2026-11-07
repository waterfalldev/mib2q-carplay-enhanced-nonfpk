/*
 * The phone's cluster stream as the renderer receives it: while the map window wants pictures,
 * one thread follows the hook's frame ring (common/cluster_video_ring.h) from the stream's
 * newest config and key frame. If behind, it may jump to an already queued IDR.
 * Missed decoder input restarts from the newest decodable point. When the ring
 * holds no decodable point it asks for a key frame (at most every CV_KEYFRAME_RETRY_MS).  The
 * decoder is closed when the window no longer wants pictures or the stream stops.
 */
#ifndef CR_CLUSTER_VIDEO_H
#define CR_CLUSTER_VIDEO_H

#define CV_IDLE_AFTER_MS 2000
#define CV_KEYFRAME_RETRY_MS 2000

/* Starts the thread (once); cluster_video_stop() ends it and waits, within ~100 ms. */
void cluster_video_start(void);
void cluster_video_stop(void);

/* A picture reached Screen, independent of decoder and network activity. */
void cluster_video_presented(void);

/* Whether the map window wants decoded pictures; from the map thread, every pass. */
void cluster_video_want(int wanted);

#endif
