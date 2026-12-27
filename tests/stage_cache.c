/* A fake translator with opaque data. Exercise real disk records and both
 * entry points without depending on a graphics device or a Rust install. */
#include "../src/stage_cache.h"
#include <assert.h>
#include <dirent.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/file.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

/* cccache.c names a compiler by the runtime header too */
const unsigned char cb_rt_h[] = "rt";
const unsigned int cb_rt_h_len = 2;

static int checks, builds;

int cb_shader_validate(const void *src, size_t n, char *err, size_t cap) {
    checks++;
    if (n && !memcmp(src,"!",1)) { snprintf(err,cap,"bad source"); return 0; }
    return n > 0;
}

int cb_shader_translate(const void *src, size_t n, int target, int kind, CbShader *s, char *err, size_t cap) {
    builds++;
    if (!s || !n || !memcmp(src,"!",1)) { snprintf(err,cap,"bad stage"); return 0; }
    memset(s,0,sizeof *s);
    s->data = malloc(n+1);
    assert(s->data);
    memcpy(s->data,src,n);
    ((char *)s->data)[n] = 0;
    strcpy(s->entry,"opaque");
    s->bytes = n;
    s->nbindings = 1;
    s->bindings[0].slot = kind;
    s->bindings[0].kind = target;
    return 1;
}

static void check(const char *src, int kind, int miss) {
    CbShader s;
    int before = builds;
    char err[64] = "";
    assert(cb_stage_translate(src,strlen(src),CB_MSL,kind,&s,err,sizeof err));
    assert(!*err && s.bytes == strlen(src) && !strcmp(s.data,src) && !strcmp(s.entry,"opaque"));
    assert(s.nbindings == 1 && s.bindings[0].slot == (unsigned)kind && s.bindings[0].kind == CB_MSL);
    assert(miss < 0 || builds == before + miss);
    free(s.data);
}

static void wait_ok(pid_t pid) {
    int status;
    assert(pid > 0 && waitpid(pid,&status,0) == pid && WIFEXITED(status) && WEXITSTATUS(status) == 0);
}

static int entries(char names[2][32]) {
    DIR *dir = opendir(".");
    assert(dir);
    int n = 0;
    struct dirent *e;
    while ((e = readdir(dir))) {
        if (strncmp(e->d_name,"stage@",6) || !strcmp(e->d_name,"stage@lock")) continue;
        struct stat st;
        assert(!stat(e->d_name,&st) && !(st.st_mode & 077));
        if (n < 2) {
            assert(strlen(e->d_name) < 32);
            strcpy(names[n],e->d_name);
        }
        n++;
    }
    closedir(dir);
    return n;
}

/* The file is opaque to this layer. Only a whole record from the
 * same device may reach the Vulkan header check. */
static void pipelines(const char *program) {
    const char *name = "pipelines@1";
    size_t n;
    cb_stage_open(program,CB_SPV,"device A",8);
    assert(!cb_pipe_cache_read(&n) && !n);
    cb_pipe_cache_write("first",5);
    cb_stage_close();
    cb_stage_open(program,CB_SPV,"device B",8);
    assert(!cb_pipe_cache_read(&n) && !n);
    cb_stage_close();
    cb_stage_open(program,CB_SPV,"device A",8);
    char *p = cb_pipe_cache_read(&n);
    assert(p && n == 5 && !memcmp(p,"first",5));
    free(p);
    int old = open(name,O_RDONLY);
    assert(old >= 0);
    cb_pipe_cache_write("replacement",11);
    assert(lseek(old,-5,SEEK_END) > 0);
    char bytes[5];
    assert(read(old,bytes,5) == 5 && !memcmp(bytes,"first",5));
    close(old);
    p = cb_pipe_cache_read(&n);
    assert(p && n == 11 && !memcmp(p,"replacement",11));
    free(p);
    int fd = open(name,O_RDWR);
    assert(fd >= 0 && lseek(fd,-1,SEEK_END) > 0 && write(fd,"!",1) == 1);
    assert(!cb_pipe_cache_read(&n) && !n);
    assert(!ftruncate(fd,10));
    assert(!cb_pipe_cache_read(&n) && !n);
    assert(!ftruncate(fd,CB_PIPE_CACHE_LIMIT + 1024));
    assert(!cb_pipe_cache_read(&n) && !n);
    close(fd);
    assert(!unlink(name) && !symlink("stage@lock",name));
    assert(!cb_pipe_cache_read(&n) && !n);
    assert(!unlink(name));
    cb_stage_close();
}

int main(int argc, char **argv) {
    char program[4096], dir[4096], names[2][32], error[64];
    /* Both empty directories are owned by the test script. */
    assert(realpath("program",program) && realpath("cache",dir));
    assert(!chdir(dir));
    setenv("CBANG_STAGE_CACHE",dir,1);
    cb_stage_open(program,CB_MSL,"A",1);
    /* Entries written by the portable build must also hit in the build
     * with system SHA-256, including a payload larger than a block. */
    if (argc == 2) {
        int miss = !strcmp(argv[1],"write");
        char src[128*1024];
        memset(src,'x',sizeof src - 1);
        src[sizeof src - 1] = 0;
        assert(cb_stage_validate(src,strlen(src),error,sizeof error) && checks == miss);
        check(src,CB_FRAGMENT,miss);
        cb_stage_close();
        return 0;
    }
    check("one",CB_VERTEX,1);
    check("one",CB_VERTEX,0);
    check("one",CB_FRAGMENT,1);
    assert(entries(names)==2);
    /* Same input, two different stage records in one another's slots. */
    assert(!rename(names[0],"swap") && !rename(names[1],names[0]) && !rename("swap",names[1]));
    check("one",CB_FRAGMENT,1);
    check("one",CB_VERTEX,1);
    check("one",CB_FRAGMENT,0);
    for (int i=0; i<2; i++) {
        assert(entries(names)>=2);
        DIR *d = opendir(".");
        struct dirent *e;
        while ((e = readdir(d))) {
            if (strncmp(e->d_name,"stage@",6) || !strcmp(e->d_name,"stage@lock")) continue;
            int fd = open(e->d_name,O_RDWR);
            assert(fd>=0);
            if (!i) assert(pwrite(fd,"!",1,lseek(fd,0,SEEK_END)-1)==1);
            else assert(!ftruncate(fd,3));
            close(fd);
        }
        check("one",CB_VERTEX,1);
        check("one",CB_VERTEX,0);
        closedir(d);
    }
    check("two",CB_VERTEX,1);
    check("two",CB_STRIP_VERTEX,1);
    check("two",CB_POINT_VERTEX,1);
    assert(cb_stage_validate("two",3,error,sizeof error) && checks == 1);
    cb_stage_close();
    pid_t child = fork();
    if (!child) {
        cb_stage_open(program,CB_MSL,"A",1);
        check("two",CB_VERTEX,0);
        assert(cb_stage_validate("two",3,error,sizeof error) && checks == 1);
        cb_stage_close();
        _exit(0);
    }
    wait_ok(child);
    cb_stage_open(program,CB_MSL,"B",1);
    check("two",CB_VERTEX,1);
    assert(cb_stage_validate("two",3,error,sizeof error) && checks==2);
    for (int i=0; i<2; i++) {
        CbShader s;
        assert(!cb_stage_validate("!",1,error,sizeof error) && checks==3+i && !strcmp(error,"bad source"));
        assert(!cb_stage_translate("!",1,CB_MSL,CB_VERTEX,&s,error,sizeof error) && !strcmp(error,"bad stage"));
    }
    int lock = open("stage@lock",O_WRONLY);
    assert(lock>=0 && !flock(lock,LOCK_EX));
    check("busy",CB_VERTEX,1);
    close(lock);
    check("busy",CB_VERTEX,1);
    check("busy",CB_VERTEX,0);
    cb_stage_close();
    /* Disabled and unsafe paths must not reuse a known entry. */
    setenv("CBANG_STAGE_CACHE","off",1);
    cb_stage_open(program,CB_MSL,"B",1);
    check("two",CB_VERTEX,1);
    cb_stage_close();
    assert(!symlink(dir,"../alias"));
    char path[8192];
    snprintf(path,sizeof path,"%.*s/alias",(int)(strrchr(dir,'/')-dir),dir);
    setenv("CBANG_STAGE_CACHE",path,1);
    cb_stage_open(program,CB_MSL,"B",1);
    check("two",CB_VERTEX,1);
    cb_stage_close();
    snprintf(path,sizeof path,"%s/data/records",program);
    setenv("CBANG_STAGE_CACHE",path,1);
    cb_stage_open(program,CB_MSL,"B",1);
    check("two",CB_VERTEX,1);
    check("two",CB_VERTEX,1);
    cb_stage_close();
    assert(access(path,F_OK));
    setenv("CBANG_STAGE_CACHE",dir,1);
    cb_stage_open(dir,CB_MSL,"B",1);
    check("two",CB_VERTEX,1);
    cb_stage_close();
    assert(!chmod(dir,0755));
    cb_stage_open(program,CB_MSL,"B",1);
    check("two",CB_VERTEX,1);
    cb_stage_close();
    assert(!chmod(dir,0700));
    /* The default path goes to the user's cache, independently of the
     * program. Exercise a record larger than the original 512 KiB cap. */
    unsetenv("CBANG_STAGE_CACHE");
    unsetenv("CBANG_CACHE");
    setenv("XDG_CACHE_HOME",dir,1);
    cb_stage_open(program,CB_MSL,"B",1);
    char *large = malloc(1024*1024+2);
    assert(large);
    memset(large,'x',1024*1024+1);
    large[1024*1024+1] = 0;
    check(large,CB_FRAGMENT,1);
    check(large,CB_FRAGMENT,1);
    large[1024*1024] = 0;
    check(large,CB_FRAGMENT,1);
    check(large,CB_FRAGMENT,0);
    free(large);
    cb_stage_close();
    setenv("CBANG_STAGE_CACHE",dir,1);
    pid_t writers[2];
    for (int i=0; i<2; i++) {
        writers[i]=fork();
        if (!writers[i]) {
            cb_stage_open(program,CB_MSL,"B",1);
            for (int j=0; j<1200; j++) {
                char text[48];
                snprintf(text,sizeof text,"record %d",i ? j : 1199-j);
                check(text,CB_COMPUTE,-1);
            }
            cb_stage_close();
            _exit(0);
        }
    }
    wait_ok(writers[0]); wait_ok(writers[1]);
    int n = entries(names);
    assert(n > 100 && n <= 512);
    pipelines(program);
    puts("Stage cache tests passed");
}
