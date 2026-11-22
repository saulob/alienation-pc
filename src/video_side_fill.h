/* Video side fill: the title and intro videos are pre-rendered 16:9 and sit centred in a wider frame with nothing beside
 * them. While one shows frames, the post-process pass dims-and-blurs the video's own picture into the black side bands
 * (src/aln_ultrawide.h video_half). Every other video (splash and logos, loading, cutscenes) keeps its black bands, and
 * the video itself is never touched. */
#ifndef ALN_VIDEO_SIDE_FILL_H
#define ALN_VIDEO_SIDE_FILL_H

#ifdef __cplusplus
extern "C" {
#endif

typedef enum { VIDEO_FILL_NONE, VIDEO_FILL_TITLE, VIDEO_FILL_INTRO } VideoFillPolicy;

/* The policy of a source, from its file name alone: title.mp4 and intro.mp4, any case or separator; else none. */
VideoFillPolicy video_side_fill_policy(const char *path);

void video_side_fill_enable(int enabled);

void video_side_fill_added(const void *player, const char *path);
void video_side_fill_frame(const void *player);
void video_side_fill_stopped(const void *player);

/* The policy of the video that shows frames now; none when none does. */
VideoFillPolicy video_side_fill_showing(void);

/* The video's half width in frame texture coordinates while a video shows and the frame is wider than 16:9; 0 otherwise. */
float video_side_fill_half_extent(int width, int height);

#ifdef __cplusplus
}
#endif

#endif
