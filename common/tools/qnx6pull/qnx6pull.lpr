program qnx6pull;
{ Read-only copy of a directory tree out of a QNX6 image.
  bb10mt can only mount images through Linux libfuse; this avoids FUSE on macOS. }
{$mode objfpc}{$H+}
uses
  {$I mormot.uses.inc}
  Classes, SysUtils, BaseUnix, Math, qnx6, qnx6.types, qnx.utils;

var
  FS: TQNX6Fs;
  Copied: integer = 0;

function ReadLinkTarget(idx: dword): string;
var
  Buff: array of byte;
  l: qword;
begin
  l := FS.Inodes[idx].size;
  SetLength(Buff, FS.BlockSize);
  FS.ReadBlock(FS.Inodes[idx].blocks[0], @Buff[0]);
  SetString(Result, PChar(@Buff[0]), Min(l, FS.BlockSize));
end;

procedure Pull(const QPath, LPath: string);
var
  Entries: TDirEntryInfoArray;
  i: integer;
  M: TMemoryStream;
  q, l: string;
begin
  if qnx6_readDir(FS, QPath, Entries) <> 0 then
    raise Exception.Create('Cannot read dir ' + QPath);
  ForceDirectories(LPath);
  for i := 0 to High(Entries) do
  begin
    q := ExcludeTrailingPathDelimiter(QPath) + '/' + Entries[i].Name;
    l := IncludeTrailingPathDelimiter(LPath) + Entries[i].Name;
    if FpS_ISDIR(Entries[i].Mode) then
      Pull(q, l)
    else if fpS_ISLNK(Entries[i].Mode) then
    begin
      DeleteFile(l);
      fpSymlink(PChar(ReadLinkTarget(Entries[i].InodeIdx)), PChar(l));
    end
    else if FpS_ISREG(Entries[i].Mode) then
    begin
      M := TMemoryStream.Create;
      try
        if qnx6_readFile(FS, q, M) <> 0 then
          raise Exception.Create('Cannot read file ' + q);
        M.SaveToFile(l);
        fpChmod(PChar(l), Entries[i].Mode and $1FF);
        Inc(Copied);
      finally
        M.Free;
      end;
    end;
  end;
end;

procedure List(const QPath: string);
var
  Entries: TDirEntryInfoArray;
  i: integer;
begin
  if qnx6_readDir(FS, QPath, Entries) <> 0 then
    raise Exception.Create('Cannot read dir ' + QPath);
  for i := 0 to High(Entries) do
    WriteLn(Format('%6x %12d %s', [Entries[i].Mode, Entries[i].Size, Entries[i].Name]));
end;

var
  Stream: TFileStream;
begin
  if not (((ParamStr(1) = 'ls') and (ParamCount = 3)) or
          ((ParamStr(1) = 'pull') and (ParamCount = 4))) then
  begin
    WriteLn('usage: qnx6pull ls <image> <qnx_path>');
    WriteLn('       qnx6pull pull <image> <qnx_path> <local_dir>');
    Halt(1);
  end;
  Stream := TFileStream.Create(ParamStr(2), fmOpenRead or fmShareDenyWrite);
  FS := TQNX6Fs.Create(Stream);
  try
    FS.Open(False);
    if ParamStr(1) = 'ls' then
      List(ParamStr(3))
    else
    begin
      Pull(ParamStr(3), ParamStr(4));
      WriteLn('Copied files: ', Copied);
    end;
  finally
    FS.Free;
    Stream.Free;
  end;
end.
