#include "tts.h"
#include <fcntl.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <unistd.h>

struct TtsEngine {
    GMutex lock;
    GCond cond;
    char *pending;      /* 只保留最新一条待播报文本, 避免导航语音延迟堆积 */
    gboolean enabled;
    gboolean stop;
    GThread *thread;
};

static void speak_sync(const char *text)
{
    if (!text || !*text)
        return;

    int pfd[2];
    if (pipe(pfd) != 0)
        return;

    pid_t p1 = fork();
    if (p1 == 0) {
        dup2(pfd[1], STDOUT_FILENO);
        close(pfd[0]);
        close(pfd[1]);
        /* 丢弃 stderr 避免终端刷屏 */
        int devnull = open("/dev/null", O_RDWR);
        if (devnull >= 0) {
            dup2(devnull, STDERR_FILENO);
            close(devnull);
        }
        char *argv[] = { "espeak-ng", "-v", "cmn", "-s", "165", "--stdout", (char *)text, NULL };
        execvp("espeak-ng", argv);
        _exit(127);
    }

    pid_t p2 = fork();
    if (p2 == 0) {
        dup2(pfd[0], STDIN_FILENO);
        close(pfd[0]);
        close(pfd[1]);
        int devnull = open("/dev/null", O_RDWR);
        if (devnull >= 0) {
            dup2(devnull, STDOUT_FILENO);
            dup2(devnull, STDERR_FILENO);
            close(devnull);
        }
        char *argv1[] = { "pw-play", "-", NULL };
        execvp("pw-play", argv1);
        char *argv2[] = { "aplay", "-q", "-", NULL };
        execvp("aplay", argv2);
        _exit(127);
    }

    close(pfd[0]);
    close(pfd[1]);
    if (p1 > 0) waitpid(p1, NULL, 0);
    if (p2 > 0) waitpid(p2, NULL, 0);
}

static gpointer tts_worker(gpointer ud)
{
    TtsEngine *t = ud;
    for (;;) {
        g_mutex_lock(&t->lock);
        while (!t->stop && !t->pending)
            g_cond_wait(&t->cond, &t->lock);
        if (t->stop) {
            g_mutex_unlock(&t->lock);
            break;
        }
        char *msg = t->pending;
        t->pending = NULL;
        gboolean en = t->enabled;
        g_mutex_unlock(&t->lock);

        if (en && msg)
            speak_sync(msg);
        g_free(msg);
    }
    return NULL;
}

TtsEngine *tts_new(void)
{
    TtsEngine *t = g_new0(TtsEngine, 1);
    g_mutex_init(&t->lock);
    g_cond_init(&t->cond);
    t->enabled = TRUE;
    t->thread = g_thread_new("tts", tts_worker, t);
    return t;
}

void tts_free(TtsEngine *t)
{
    if (!t)
        return;
    g_mutex_lock(&t->lock);
    t->stop = TRUE;
    g_free(t->pending);
    t->pending = NULL;
    g_cond_signal(&t->cond);
    g_mutex_unlock(&t->lock);
    if (t->thread)
        g_thread_join(t->thread);
    g_cond_clear(&t->cond);
    g_mutex_clear(&t->lock);
    g_free(t);
}

void tts_set_enabled(TtsEngine *t, gboolean enabled)
{
    if (!t) return;
    g_mutex_lock(&t->lock);
    t->enabled = enabled;
    g_mutex_unlock(&t->lock);
}

gboolean tts_is_enabled(TtsEngine *t)
{
    if (!t) return FALSE;
    g_mutex_lock(&t->lock);
    gboolean en = t->enabled;
    g_mutex_unlock(&t->lock);
    return en;
}

void tts_speak(TtsEngine *t, const char *text)
{
    if (!t || !text || !*text)
        return;
    g_mutex_lock(&t->lock);
    if (t->enabled && !t->stop) {
        g_free(t->pending);
        t->pending = g_strdup(text);
        g_cond_signal(&t->cond);
    }
    g_mutex_unlock(&t->lock);
}
