#include <windows.h>
#include <nxdk/xbe.h>
#include <xboxkrnl/xboxkrnl.h>
#include <stdio.h>
#include <string.h>
#include "dashboard_save.h"

/* Publish complete files so an interrupted first boot can retry. */
static void publish(const char* path,const void* data,DWORD size) {
    if(GetFileAttributesA(path)!=INVALID_FILE_ATTRIBUTES)return;
    char tmp[MAX_PATH];snprintf(tmp,sizeof(tmp),"%s.tmp",path);
    HANDLE file=CreateFileA(tmp,GENERIC_WRITE,0,NULL,CREATE_ALWAYS,FILE_ATTRIBUTE_NORMAL,NULL);
    if(file==INVALID_HANDLE_VALUE)return;
    DWORD count=0;IO_STATUS_BLOCK io;
    int ok=WriteFile(file,data,size,&count,NULL) && count==size && NT_SUCCESS(NtFlushBuffersFile(file,&io));
    if(CloseHandle(file) && ok)MoveFileA(tmp,path);
    DeleteFileA(tmp);
}
static void icon(const char* name,const char* dest) {
    if(GetFileAttributesA(dest)!=INVALID_FILE_ATTRIBUTES)return;
    PXBE_SECTION_HEADER section=nxXbeGetSectionByName(name);
    if(section && NT_SUCCESS(XeLoadSection(section))){
        publish(dest,(const void*)section->VirtualAddress,section->FileSize);
        XeUnloadSection(section);
    }
}
void xb_save_metadata(void) {
    static const WCHAR title[]=L"\xfeff[default]\r\nTitleName=Star Wars: Shadows of the Empire\r\n";
    static const WCHAR game[]=L"\xfeff[default]\r\nName=Game Progress\r\n";
    publish(XB_TITLE_DIR "\\TitleMeta.xbx",title,sizeof(title)-sizeof(WCHAR));
    publish(XB_SAVE_DIR "\\SaveMeta.xbx",game,sizeof(game)-sizeof(WCHAR));
    icon("$$XTIMAGE",XB_TITLE_DIR "\\TitleImage.xbx");
    icon("$$XSIMAGE",XB_SAVE_DIR "\\SaveImage.xbx");
}
