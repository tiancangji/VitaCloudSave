#include "test_save.c"
#include <stdarg.h>
void *memmove(void *d,const void *s,size_t n){char *p=d;const char *q=s;if(p>q){while(n){--n;p[n]=q[n];}}else{while(n--)*p++=*q++;}return d;}
void *memcpy(void *d,const void *s,size_t n){char *p=d;const char *q=s;while(n--)*p++=*q++;return d;}
char *strrchr(const char *s,int c){char *p=0;while(*s){if(*s==c)p=(char*)s;s++;}return p;}
size_t strlen(const char *s) { const char *p=s; while(*p) p++; return p-s; }
char *strchr(const char *s,int c) { while(*s && *s!=c) s++; return *s==c?(char*)s:0; }
int strncmp(const char *a,const char *b,size_t n) { while(n--){if(*a!=*b)return *a-*b;if(!*a)return 0;a++;b++;}return 0;}
int strcmp(const char *a,const char *b) {return strncmp(a,b,0x100000);}
int snprintf(char *o,size_t cap,const char *f,...){
 va_list v;va_start(v,f);size_t len=0;
 while(*f){if(*f=='%'){f+=2;const char *s=va_arg(v,const char*);while(*s){if(len+1<cap)o[len]=*s;len++;s++;}}else{if(len+1<cap)o[len]=*f;len++;f++;}}
 o[len<cap?len:cap-1]=0;va_end(v);return len;
}
typedef struct { uint64_t rx_bytes; } HttpRespSink;
int sink_write(HttpRespSink *s,const uint8_t *d,size_t n){s->rx_bytes+=n;return 1;}
void *memset(void *d,int c,size_t n){char *s=d;while(n--)*s++=c;return d;}
char *strstr(const char *s,const char *n){while(*s){if(!strncmp(s,n,strlen(n)))return (char*)s;++s;}return 0;}
#include "../native_ui/chunk.h"
static int check_chunk(void) {
 const char *t="4;x=xx\r\ntest\r\n3\r\n123\r\n0\r\nX-Test: yes\r\n\r\n";
 for(int n=1;n<50;n++) {
   HttpRespSink sink={0};ChunkDec cd;
   memset(&cd,0,sizeof(cd));
   for(size_t i=0;i<strlen(t);i+=n){
     size_t k=strlen(t)-i; if(k>n)k=n;
     if(!chunk_feed(&cd,&sink,(const uint8_t*)(t+i),k))return 91;
   }
   if(cd.state!=3 || sink.rx_bytes!=7)return 92;
 }
 HttpRespSink sink={VCS_MAX_BYTES-2};ChunkDec cd;
 memset(&cd,0,sizeof(cd));
 if(chunk_feed(&cd,&sink,(const uint8_t*)"3\r\n",3))return 93;
 memset(&cd,0,sizeof(cd));
 if(chunk_feed(&cd,&sink,(const uint8_t*)"2\n",2))return 94;
 memset(&cd,0,sizeof(cd));
 if(!chunk_feed(&cd,&sink,(const uint8_t*)"0\r\n",3)||cd.state==3)return 95;
 return 0;
}
void _start(void) { int rc=main(); if (!rc)rc=check_chunk(); __asm__ volatile("mov r0, %0\n swi 0x11"::"r"(rc):"r0"); }
