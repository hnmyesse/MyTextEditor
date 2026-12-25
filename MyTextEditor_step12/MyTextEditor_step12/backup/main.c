#define _POSIX_C_SOURCE 200809L
#include <ncurses.h>
#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <sys/types.h>
#include <unistd.h>

#define MAX_FILES 10
#define HIST 40
#define CLIP 32768
#define CTRL(k) ((k) & 0x1f)

typedef struct {
    char **line;
    int n, x, y, dirty;
} State;
typedef struct {
    char **line;
    int n, x, y, rowoff, coloff, dirty;
    char name[512];
    State undo[HIST], redo[HIST];
    int nu, nr;
    time_t autosave_time;
} Buffer;

static Buffer files[MAX_FILES];
static int nfiles=0, current=0, rows, cols, running=1;
static int numbers=1, tabsize=4, spaces=1;
static int selecting=0, ax=0, ay=0;
static char clip[CLIP]="", search[256]="", status[512]="Ready";
#define E files[current]

static void message(const char *s) { snprintf(status,sizeof status,"%s",s); }
static void free_lines(char **a,int n) { for(int i=0;i<n;i++) free(a[i]); free(a); }
static void state_free(State *s) { free_lines(s->line,s->n); memset(s,0,sizeof *s); }
static int addline(Buffer *b,int at,const char *s,size_t len) {
    char *v=malloc(len+1); if(!v) return 0;
    memcpy(v,s,len); v[len]=0;
    char **q=realloc(b->line,sizeof(char*)*(size_t)(b->n+1));
    if(!q){free(v);return 0;}
    b->line=q; memmove(q+at+1,q+at,sizeof(char*)*(size_t)(b->n-at));
    q[at]=v; b->n++; return 1;
}
static int ensure(Buffer *b) { return b->n ? 1 : addline(b,0,"",0); }
static int state_copy(Buffer *b,State *s) {
    memset(s,0,sizeof *s); s->n=b->n; s->x=b->x; s->y=b->y; s->dirty=b->dirty;
    if(!s->n) return 1;
    s->line=calloc((size_t)s->n,sizeof(char*)); if(!s->line) return 0;
    for(int i=0;i<s->n;i++){
        size_t z=strlen(b->line[i]); s->line[i]=malloc(z+1);
        if(!s->line[i]){free_lines(s->line,i);s->line=NULL;return 0;}
        memcpy(s->line[i],b->line[i],z+1);
    } return 1;
}
static void stack_clear(State *s,int *n){for(int i=0;i<*n;i++)state_free(&s[i]);*n=0;}
static void push(State *s,int *n,Buffer *b){
    State t; if(!state_copy(b,&t)){message("Cannot allocate undo history");return;}
    if(*n==HIST){state_free(&s[0]);memmove(s,s+1,sizeof(State)*(HIST-1));(*n)--;}
    s[(*n)++]=t;
}
static void saveundo(void){push(E.undo,&E.nu,&E);stack_clear(E.redo,&E.nr);}
static void restore(Buffer *b,State *s){
    free_lines(b->line,b->n); b->line=s->line;b->n=s->n;b->x=s->x;b->y=s->y;b->dirty=s->dirty;
    s->line=NULL;s->n=0;ensure(b);
    if(b->y<0)b->y=0;
    if(b->y>=b->n)b->y=b->n-1;
    int z=(int)strlen(b->line[b->y]);if(b->x<0)b->x=0;if(b->x>z)b->x=z;
}
static void undo(void){if(!E.nu){message("Nothing to undo");return;}push(E.redo,&E.nr,&E);State s=E.undo[--E.nu];restore(&E,&s);message("Undo");}
static void redo(void){if(!E.nr){message("Nothing to redo");return;}push(E.undo,&E.nu,&E);State s=E.redo[--E.nr];restore(&E,&s);message("Redo");}
static int load(Buffer *b,const char *name){
    snprintf(b->name,sizeof b->name,"%s",name); FILE *f=fopen(name,"r");
    if(!f){if(addline(b,0,"",0)){b->dirty=0;return 1;}return 0;}
    char *line=NULL;size_t cap=0;ssize_t n;
    while((n=getline(&line,&cap,f))!=-1){
        while(n>0&&(line[n-1]=='\n'||line[n-1]=='\r'))n--;
        if(!addline(b,b->n,line,(size_t)n)){free(line);fclose(f);return 0;}
    }
    free(line);int bad=ferror(f);fclose(f);
    if(bad||!ensure(b))return 0;
    b->dirty=0;
    return 1;
}
static int save(Buffer *b){
    FILE *f=fopen(b->name,"w");if(!f)return 0;

    /* Write a newline after EVERY editor line, including the last one. */
    for(int i=0;i<b->n;i++){
        if(fputs(b->line[i],f)==EOF || fputc('\n',f)==EOF){
            fclose(f);
            return 0;
        }
    }

    if(fclose(f))return 0;
    b->dirty=0;
    return 1;
}
static void autosave(Buffer *b){
    time_t now=time(NULL);if(!b->dirty||now-b->autosave_time<30)return;
    char path[600];snprintf(path,sizeof path,"%s.autosave",b->name);
    FILE *f=fopen(path,"w");if(!f)return;
    for(int i=0;i<b->n;i++){fputs(b->line[i],f);fputc('\n',f);}
    fclose(f);b->autosave_time=now;
}
static int prompt(const char *label, char *out, int size)
{
    /*
       The main editor loop uses timeout(500).
       For prompts, wait indefinitely so the input does not disappear
       after half a second.
    */
    timeout(-1);

    echo();
    curs_set(1);

    move(rows - 2, 0);
    clrtoeol();
    addnstr(label, cols - 1);
    refresh();

    int result = getnstr(out, size - 1);

    noecho();

    /* Restore the normal timeout used by the editor loop. */
    timeout(500);

    return result != ERR;
}
static void changed(void){E.dirty=1;}
static void insertchar(int c){
    char *s=E.line[E.y];int n=(int)strlen(s);char *p=realloc(s,(size_t)n+2);
    if(!p){message("Out of memory");return;}E.line[E.y]=p;
    memmove(p+E.x+1,p+E.x,(size_t)(n-E.x+1));p[E.x++]=(char)c;changed();
}
static void newline(void){
    char *s=E.line[E.y];int n=(int)strlen(s),indent=0;
    while(indent<E.x&&(s[indent]==' '||s[indent]=='\t'))indent++;
    char *tail=malloc((size_t)(n-E.x)+(size_t)indent+1);if(!tail)return;
    memcpy(tail,s+E.x,(size_t)(n-E.x));memset(tail+n-E.x,' ',(size_t)indent);tail[n-E.x+indent]=0;
    if(!addline(&E,E.y+1,tail,strlen(tail))){free(tail);return;}free(tail);
    E.line[E.y][E.x]=0;E.y++;E.x=indent;changed();
}
static void backspace(void){
    if(E.x){char *s=E.line[E.y];int n=(int)strlen(s);memmove(s+E.x-1,s+E.x,(size_t)(n-E.x+1));E.x--;changed();}
    else if(E.y){int a=(int)strlen(E.line[E.y-1]),b=(int)strlen(E.line[E.y]);
        char *p=realloc(E.line[E.y-1],(size_t)a+(size_t)b+1);if(!p)return;E.line[E.y-1]=p;
        memcpy(p+a,E.line[E.y],(size_t)b+1);free(E.line[E.y]);
        memmove(E.line+E.y,E.line+E.y+1,sizeof(char*)*(size_t)(E.n-E.y-1));E.n--;E.y--;E.x=a;changed();}
}
static void del(void){
    int n=(int)strlen(E.line[E.y]);
    if(E.x<n){memmove(E.line[E.y]+E.x,E.line[E.y]+E.x+1,(size_t)(n-E.x));changed();}
    else if(E.y+1<E.n){int z=(int)strlen(E.line[E.y+1]);char *p=realloc(E.line[E.y],(size_t)n+(size_t)z+1);if(!p)return;
        E.line[E.y]=p;memcpy(p+n,E.line[E.y+1],(size_t)z+1);free(E.line[E.y+1]);
        memmove(E.line+E.y+1,E.line+E.y+2,sizeof(char*)*(size_t)(E.n-E.y-2));E.n--;changed();}
}
static void clamp(void){if(E.y<0)E.y=0;if(E.y>=E.n)E.y=E.n-1;int n=(int)strlen(E.line[E.y]);if(E.x<0)E.x=0;if(E.x>n)E.x=n;}
static void move_cursor(int k){
    int n=(int)strlen(E.line[E.y]);
    switch(k){
        case KEY_LEFT:if(E.x)E.x--;else if(E.y){E.y--;E.x=(int)strlen(E.line[E.y]);}break;
        case KEY_RIGHT:if(E.x<n)E.x++;else if(E.y+1<E.n){E.y++;E.x=0;}break;
        case KEY_UP:if(E.y)E.y--;break;case KEY_DOWN:if(E.y+1<E.n)E.y++;break;
        case KEY_HOME:case CTRL('A'):E.x=0;break;case KEY_END:case CTRL('E'):E.x=(int)strlen(E.line[E.y]);break;
        case KEY_PPAGE:E.y-=rows-6;if(E.y<0)E.y=0;break;
        case KEY_NPAGE:E.y+=rows-6;if(E.y>=E.n)E.y=E.n-1;break;
    }clamp();
}
static void wordleft(void){while(E.x&&isspace((unsigned char)E.line[E.y][E.x-1]))E.x--;while(E.x&&(isalnum((unsigned char)E.line[E.y][E.x-1])||E.line[E.y][E.x-1]=='_'))E.x--;}
static void wordright(void){int n=(int)strlen(E.line[E.y]);while(E.x<n&&(isalnum((unsigned char)E.line[E.y][E.x])||E.line[E.y][E.x]=='_'))E.x++;while(E.x<n&&isspace((unsigned char)E.line[E.y][E.x]))E.x++;}
static int before(int y,int x,int yy,int xx){return y<yy||(y==yy&&x<xx);}
static void bounds(int *sy,int *sx,int *ey,int *ex){if(before(ay,ax,E.y,E.x)){*sy=ay;*sx=ax;*ey=E.y;*ex=E.x;}else{*sy=E.y;*sx=E.x;*ey=ay;*ex=ax;}}
static int selected(int y,int x){
    if(!selecting)return 0;
    int sy,sx,ey,ex;bounds(&sy,&sx,&ey,&ex);
    if(y<sy||y>ey)return 0;
    if(sy==ey)return x>=sx&&x<ex;
    if(y==sy)return x>=sx;
    if(y==ey)return x<ex;
    return 1;
}
static void copycut(int cut){
    if(!selecting){message("No selection");return;}int sy,sx,ey,ex;bounds(&sy,&sx,&ey,&ex);size_t used=0;
    for(int y=sy;y<=ey&&used<CLIP-1;y++){int a=y==sy?sx:0,b=y==ey?ex:(int)strlen(E.line[y]);if(b>a){size_t n=(size_t)(b-a);if(n>CLIP-1-used)n=CLIP-1-used;memcpy(clip+used,E.line[y]+a,n);used+=n;}if(y<ey&&used<CLIP-1)clip[used++]='\n';}
    clip[used]=0;
    if(cut){saveundo();if(sy==ey)memmove(E.line[sy]+sx,E.line[sy]+ex,strlen(E.line[sy]+ex)+1);
        else{size_t a=(size_t)sx,b=strlen(E.line[ey]+ex);char *p=malloc(a+b+1);if(!p)return;memcpy(p,E.line[sy],a);memcpy(p+a,E.line[ey]+ex,b+1);free(E.line[sy]);E.line[sy]=p;
            for(int y=sy+1;y<=ey;y++)free(E.line[y]);
            memmove(E.line+sy+1,E.line+ey+1,sizeof(char*)*(size_t)(E.n-ey-1));E.n-=ey-sy;}
        E.y=sy;E.x=sx;changed();}
    selecting=0;message(cut?"Cut":"Copied");
}
static void paste(void){if(!clip[0]){message("Clipboard empty");return;}saveundo();for(size_t i=0;clip[i];i++){if(clip[i]=='\n')newline();else insertchar((unsigned char)clip[i]);}}
static int findtext(const char *q, int reverse)
{
    if (!q || !q[0]) {
        return 0;
    }

    if (!reverse) {
        /* Search from the cursor to the end of the current line. */
        char *p = strstr(E.line[E.y] + E.x, q);
        if (p) {
            E.x = (int)(p - E.line[E.y]);
            return 1;
        }

        /* Then search all lines after the current line. */
        for (int y = E.y + 1; y < E.n; y++) {
            p = strstr(E.line[y], q);
            if (p) {
                E.y = y;
                E.x = (int)(p - E.line[y]);
                return 1;
            }
        }

        /* Wrap: search lines before the current line. */
        for (int y = 0; y < E.y; y++) {
            p = strstr(E.line[y], q);
            if (p) {
                E.y = y;
                E.x = (int)(p - E.line[y]);
                return 1;
            }
        }

        /* Finally, search the part of the current line before the cursor. */
        p = strstr(E.line[E.y], q);
        if (p && (int)(p - E.line[E.y]) < E.x) {
            E.x = (int)(p - E.line[E.y]);
            return 1;
        }
    } else {
        /* Search backwards from just before the cursor. */
        for (int y = E.y; y >= 0; y--) {
            char *line = E.line[y];
            int limit = (y == E.y) ? E.x : (int)strlen(line);
            char *p = NULL;
            char *scan = line;

            while ((scan = strstr(scan, q)) != NULL &&
                   (int)(scan - line) < limit) {
                p = scan;
                scan++;
            }

            if (p) {
                E.y = y;
                E.x = (int)(p - line);
                return 1;
            }
        }

        /* Wrap backwards: search lines after the current line. */
        for (int y = E.n - 1; y > E.y; y--) {
            char *line = E.line[y];
            char *p = NULL;
            char *scan = line;

            while ((scan = strstr(scan, q)) != NULL) {
                p = scan;
                scan++;
            }

            if (p) {
                E.y = y;
                E.x = (int)(p - line);
                return 1;
            }
        }
    }

    return 0;
}
static void findprompt(int rev)
{
    char q[256];
    snprintf(q, sizeof q, "%s", search);

    if (!prompt(rev ? "Find previous: " : "Find: ", q, sizeof q)) {
        return;
    }

    if (q[0]) {
        snprintf(search, sizeof search, "%s", q);
    } else if (!search[0]) {
        message("Enter a word to search");
        return;
    }

    if (findtext(search, rev)) {
        message("Match found");
    } else {
        message("Not found in this file");
    }
}
static void replaceprompt(void){
    char a[256]="",b[256]="";if(!prompt("Find: ",a,sizeof a)||!a[0])return;if(!prompt("Replace with: ",b,sizeof b))return;
    saveundo();int total=0;size_t an=strlen(a),bn=strlen(b);
    for(int y=0;y<E.n;y++){char *src=E.line[y],*p=src;int count=0;while((p=strstr(p,a))){count++;p+=an;}if(!count)continue;
        size_t outlen=strlen(src)-(size_t)count*an+(size_t)count*bn;char *out=malloc(outlen+1);if(!out)return;char *d=out; p=src; char *hit;
        while((hit=strstr(p,a))){size_t z=(size_t)(hit-p);memcpy(d,p,z);d+=z;memcpy(d,b,bn);d+=bn;p=hit+an;}strcpy(d,p);free(E.line[y]);E.line[y]=out;total+=count;}
    if(total){changed();snprintf(status,sizeof status,"%d replacement(s)",total);}else message("No matches");
}
static void gotoline(void){char s[32]="";if(!prompt("Go to line: ",s,sizeof s))return;char *e;long n=strtol(s,&e,10);if(e==s||*e||n<1||n>E.n){message("Invalid line");return;}E.y=(int)n-1;E.x=0;selecting=0;}
static void openfile(void){
    if(nfiles>=MAX_FILES){message("Maximum open files reached");return;}char name[512]="";if(!prompt("Open file: ",name,sizeof name)||!name[0])return;
    for(int i=0;i<nfiles;i++)if(!strcmp(files[i].name,name)){current=i;return;}
    Buffer *b=&files[nfiles];memset(b,0,sizeof *b);if(!load(b,name)){message("Could not open file");return;}current=nfiles++;message("File opened");
}
static int keyword(const char *w){
    const char *k[]={"int","char","float","double","void","if","else","for","while","do","switch","case","break","continue","return","struct","typedef","enum","static","const","unsigned","signed","long","short","sizeof","NULL","include","define","bool","true","false","size_t"};
    for(size_t i=0;i<sizeof k/sizeof k[0];i++)if(!strcmp(w,k[i]))return 1;
    return 0;
}
static void drawline(int sy,const char *s,int gutter){
    int x=0,i=0;while(s[i]&&x<cols-gutter){unsigned char c=(unsigned char)s[i];
        if(s[i]=='/'&&s[i+1]=='/'){attron(COLOR_PAIR(4));while(s[i]&&x<cols-gutter)mvaddch(sy,gutter+x++,s[i++]);attroff(COLOR_PAIR(4));break;}
        if(c=='"'||c=='\''){int q=c;attron(COLOR_PAIR(3));mvaddch(sy,gutter+x++,s[i++]);while(s[i]&&x<cols-gutter){char t=s[i];mvaddch(sy,gutter+x++,s[i++]);if(t==q)break;if(t=='\\'&&s[i])mvaddch(sy,gutter+x++,s[i++]);}attroff(COLOR_PAIR(3));continue;}
        if(isdigit(c)){attron(COLOR_PAIR(5));while(isalnum((unsigned char)s[i])||s[i]=='.'){if(x<cols-gutter)mvaddch(sy,gutter+x++,s[i]);i++;}attroff(COLOR_PAIR(5));continue;}
        if(isalpha(c)||c=='_'){char w[128];int j=0;while((isalnum((unsigned char)s[i])||s[i]=='_')&&j<127)w[j++]=s[i++];w[j]=0;if(keyword(w))attron(COLOR_PAIR(2));for(int a=0;a<j&&x<cols-gutter;a++)mvaddch(sy,gutter+x++,w[a]);if(keyword(w))attroff(COLOR_PAIR(2));continue;}
        mvaddch(sy,gutter+x++,s[i++]);
    }
}
static void draw(void){
    getmaxyx(stdscr,rows,cols);int h=rows-5;if(h<1)h=1;int gutter=numbers?6:0;
    if(E.y<E.rowoff)E.rowoff=E.y;
    if(E.y>=E.rowoff+h)E.rowoff=E.y-h+1;
    if(E.x<E.coloff)E.coloff=E.x;
    if(E.x>=E.coloff+cols-gutter)E.coloff=E.x-cols+gutter+1;
    erase();
    for(int y=0;y<h;y++){int fy=E.rowoff+y;if(fy>=E.n)continue;if(numbers){attron(A_DIM);mvprintw(y,0,"%4d ",fy+1);attroff(A_DIM);}
        const char *s=E.line[fy];if(E.coloff) s+=E.coloff;
        drawline(y,s,gutter);
        for(int x=0;x<cols-gutter;x++)if(selected(fy,E.coloff+x)){attron(A_REVERSE);chtype c=mvinch(y,gutter+x);mvaddch(y,gutter+x,c&A_CHARTEXT);attroff(A_REVERSE);}
    }
    attron(A_REVERSE);move(rows-5,0);clrtoeol();char st[1024];snprintf(st,sizeof st," %s | %d/%d | Line %d/%d Col %d | %s | U%d R%d",E.name,current+1,nfiles,E.y+1,E.n,E.x+1,E.dirty?"Modified":"Saved",E.nu,E.nr);addnstr(st,cols-1);attroff(A_REVERSE);
    move(rows-4,0);clrtoeol();addnstr(status,cols-1);attron(A_DIM);
    move(rows-3,0);clrtoeol();addnstr("^S Save ^Q Quit ^Z Undo ^Y Redo ^F Find ^P Prev ^R Replace",cols-1);
    move(rows-2,0);clrtoeol();addnstr("^G Go line ^O Open F2 Switch F3 Close ^A Home ^E End ^T Settings",cols-1);
    move(rows-1,0);clrtoeol();addnstr("^C Copy ^X Cut ^V Paste ^B Word-left ^D Word-right ^W Del-word F1 Help",cols-1);attroff(A_DIM);
    int cy=E.y-E.rowoff,cx=E.x-E.coloff+gutter;if(cy>=0&&cy<h&&cx>=0&&cx<cols)move(cy,cx);refresh();
}
static void settings(void){
    char s[16];snprintf(s,sizeof s,"%d",tabsize);if(prompt("Tab width 1-8: ",s,sizeof s)){int n=atoi(s);if(n>=1&&n<=8)tabsize=n;else message("Invalid tab width");}
    char a[8]="";if(prompt("Line numbers y/n: ",a,sizeof a)){if(a[0]=='y'||a[0]=='Y')numbers=1;else if(a[0]=='n'||a[0]=='N')numbers=0;}
    a[0]=0;if(prompt("Tab inserts spaces y/n: ",a,sizeof a)){if(a[0]=='y'||a[0]=='Y')spaces=1;else if(a[0]=='n'||a[0]=='N')spaces=0;}
    message("Settings changed for this session");
}
static void help(void){
    const char *h[]={"MyTextEditor shortcuts","^S Save  ^Q Quit  ^Z Undo  ^Y Redo","^F Find  ^P Previous  ^R Replace  ^G Go to line","^O Open file  F2 Switch buffer  F3 Close buffer","^A Home  ^E End  ^B Previous word  ^D Next word","^C Copy  ^X Cut  ^V Paste  ^W Delete previous word","Shift+arrows: select (terminal dependent)","Mouse click moves cursor; wheel scrolls","Tab inserts configured spaces or tab","F1 Help  ^T Settings","","Press any key to return."};
    erase();for(size_t i=0;i<sizeof h/sizeof h[0];i++)mvaddnstr((int)i+1,2,h[i],cols-4);refresh();getch();
}
static void mouse(void){
    MEVENT m;if(getmouse(&m)!=OK)return;
    if(m.bstate&BUTTON4_PRESSED){E.rowoff-=3;if(E.rowoff<0)E.rowoff=0;return;}
#ifdef BUTTON5_PRESSED
    if(m.bstate&BUTTON5_PRESSED){E.rowoff+=3;if(E.rowoff>=E.n)E.rowoff=E.n-1;return;}
#endif
    if(m.bstate&BUTTON1_CLICKED){int y=m.y;if(y>=0&&y<rows-5){E.y=E.rowoff+y;int gutter=numbers?6:0;E.x=E.coloff+m.x-gutter;clamp();selecting=0;}}
}
static void cleanup(void){for(int i=0;i<nfiles;i++){free_lines(files[i].line,files[i].n);stack_clear(files[i].undo,&files[i].nu);stack_clear(files[i].redo,&files[i].nr);}}
int main(int argc,char **argv){
    if(argc>MAX_FILES+1){fprintf(stderr,"Maximum %d files\n",MAX_FILES);return 1;}
    if(argc>1){for(int i=1;i<argc;i++){if(!load(&files[nfiles],argv[i])){fprintf(stderr,"Cannot open %s\n",argv[i]);cleanup();return 1;}nfiles++;}}
    else{strcpy(files[0].name,"untitled.txt");if(!addline(&files[0],0,"",0))return 1;nfiles=1;}
    initscr();raw();noecho();keypad(stdscr,TRUE);curs_set(1);timeout(500);mousemask(ALL_MOUSE_EVENTS,NULL);
    if(has_colors()){start_color();use_default_colors();init_pair(2,COLOR_CYAN,-1);init_pair(3,COLOR_GREEN,-1);init_pair(4,COLOR_BLUE,-1);init_pair(5,COLOR_MAGENTA,-1);}
    while(running){
        draw();int k=getch();autosave(&E);if(k==ERR)continue;if(k==KEY_MOUSE){mouse();continue;}if(k==KEY_RESIZE){clear();continue;}
        if(k==KEY_F(1)){help();continue;}if(k==KEY_F(2)){current=(current+1)%nfiles;selecting=0;continue;}
        if(k==KEY_F(3)){if(E.dirty)message("Save before closing this buffer");else if(nfiles>1){free_lines(E.line,E.n);stack_clear(E.undo,&E.nu);stack_clear(E.redo,&E.nr);for(int i=current;i<nfiles-1;i++)files[i]=files[i+1];nfiles--;if(current>=nfiles)current=nfiles-1;}continue;}
        if(k==KEY_SLEFT||k==KEY_SRIGHT||k==KEY_SR||k==KEY_SF){if(!selecting){selecting=1;ax=E.x;ay=E.y;}move_cursor(k==KEY_SLEFT?KEY_LEFT:k==KEY_SRIGHT?KEY_RIGHT:k==KEY_SR?KEY_UP:KEY_DOWN);continue;}
        if(k==KEY_LEFT||k==KEY_RIGHT||k==KEY_UP||k==KEY_DOWN||k==KEY_HOME||k==KEY_END||k==KEY_PPAGE||k==KEY_NPAGE){selecting=0;move_cursor(k);continue;}
        switch(k){
            case CTRL('S'):if(save(&E))message("Saved");else message("Save failed");break;
            case CTRL('Q'):if(E.dirty){message("Unsaved changes: ^S to save, ^Q again to force quit");draw();if(getch()==CTRL('Q'))running=0;}else running=0;break;
            case CTRL('Z'):undo();selecting=0;break;case CTRL('Y'):redo();selecting=0;break;
            case CTRL('A'):E.x=0;selecting=0;break;case CTRL('E'):E.x=(int)strlen(E.line[E.y]);selecting=0;break;
            case CTRL('F'):findprompt(0);selecting=0;break;case CTRL('P'):findprompt(1);selecting=0;break;
            case CTRL('N'):if(search[0]){E.x+=(int)strlen(search);clamp();if(findtext(search,0))message("Match found");else message("No match");}else message("Use ^F to start a search");selecting=0;break;
            case CTRL('R'):replaceprompt();selecting=0;break;case CTRL('G'):gotoline();break;case CTRL('O'):openfile();break;
            case CTRL('C'):copycut(0);break;case CTRL('X'):copycut(1);break;case CTRL('V'):paste();selecting=0;break;
            case CTRL('B'):wordleft();break;case CTRL('D'):wordright();break;
            case CTRL('W'):saveundo();{int old=E.x;wordleft();if(old>E.x){memmove(E.line[E.y]+E.x,E.line[E.y]+old,strlen(E.line[E.y]+old)+1);changed();}}break;
            case CTRL('T'):settings();break;
            case KEY_BACKSPACE:case 127:case 8:if(selecting)copycut(1);else{saveundo();backspace();}break;
            case KEY_DC:saveundo();del();break;
            case '\n':case '\r':case KEY_ENTER:saveundo();newline();selecting=0;break;
            case '\t':saveundo();if(spaces){for(int i=0;i<tabsize;i++)insertchar(' ');}else insertchar('\t');selecting=0;break;
            default:if(k>=32&&k<=126){if(selecting)copycut(1);saveundo();insertchar(k);selecting=0;}break;
        }clamp();
    }
    endwin();cleanup();return 0;
}

