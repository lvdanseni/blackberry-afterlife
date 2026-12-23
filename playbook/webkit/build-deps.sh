#!/bin/bash
# Cross-build the 18-dependency WPE/WebKit stack into $SYS, following
# playbook/WPE-WEBKIT-BUILD-GUIDE.md section 4.
# Usage: build-deps.sh <step|all|list>
set -uo pipefail

PB=/work/blackberry-afterlife/playbook
TC=$PB/sdk/psyden-gcc9/playbook-gcc9/qnx650
CR=$TC/bin/arm-blackberry-qnx8eabi
SYS=$PB/webkit/sysroot
SRC=$PB/webkit/src
LOGD=/work/logs
STATE=/work/state
mkdir -p "$LOGD" "$STATE" "$SYS/lib/pkgconfig"
export JOBS=$(nproc)
SDKINC=$TC/include
SDKLIB=$TC/arm-blackberry-qnx8eabi/usr/lib
SDKLIB2=$TC/arm-blackberry-qnx8eabi/lib

CF="-O2 -march=armv7-a -mtune=cortex-a9 -mfpu=neon -mfloat-abi=softfp -shared-libgcc -Wno-error=format -Wno-error=format-nonliteral -Wno-error=nonnull -I$SYS/include -include $PB/webkit/qnx-compat/qnx_compat.h"
# The psyden gcc driver needs these env vars (env.sh normally exports them);
# we set them WITHOUT prepending the cross bin to PATH so host tools stay first.
export QNX_TARGET="$TC"
export QNX_HOST="$TC/x86_64-linux"
export QNX_INC="$QNX_TARGET/include"
export QNX_BIN="$QNX_TARGET/bin"
export QNX_PREBUILT="$QNX_TARGET/arm-blackberry-qnx8eabi"
export QNX_PREBUILT_BIN="$QNX_HOST/arm-blackberry-qnx8eabi/bin"
export QNX_PREBUILT_LIBEXEC="$QNX_HOST/arm-blackberry-qnx8eabi/lib"
export QNX_PREBUILT_GCCLIB="$QNX_PREBUILT_LIBEXEC/gcc/arm-blackberry-qnx8eabi/9.3.0"
CXXF="$CF"
LD="-shared-libgcc -L$SYS/lib -lqnxcompat -Wl,-rpath-link,$SYS/lib:$SDKLIB:$SDKLIB2:$TC/x86_64-linux/arm-blackberry-qnx8eabi/lib/gcc/arm-blackberry-qnx8eabi/9.3.0"

msg() { echo "===== $(date +%H:%M:%S) $* ====="; }

# ---------------------------------------------------------------- qnxcompat
step_qnxcompat() {
  cd $PB/webkit/qnx-compat
  # two archive members on purpose: qnxfreetype.o (FT_Outline_EmboldenXY,
  # references real FreeType symbols) is pulled by the linker ONLY when a
  # consumer references it, so FreeType-free links stay dependency-free.
  $CR-gcc -c -fPIC -O2 -march=armv7-a -mtune=cortex-a9 -mfpu=neon -mfloat-abi=softfp \
    -shared-libgcc -I$SYS/include \
    -o $LOGD/qnxcompat.o qnxcompat.c > $LOGD/qnxcompat.log 2>&1 || { cat $LOGD/qnxcompat.log; return 1; }
  $CR-gcc -c -fPIC -O2 -march=armv7-a -mtune=cortex-a9 -mfpu=neon -mfloat-abi=softfp \
    -shared-libgcc -I$SYS/include -I$SDKINC/freetype2 \
    -o $LOGD/qnxfreetype.o qnxfreetype.c > $LOGD/qnxfreetype.log 2>&1 || { cat $LOGD/qnxfreetype.log; return 1; }
  rm -f $SYS/lib/libqnxcompat.a
  $CR-ar qc $SYS/lib/libqnxcompat.a $LOGD/qnxcompat.o $LOGD/qnxfreetype.o
  $CR-ranlib $SYS/lib/libqnxcompat.a
  msg "qnxcompat: OK"
}

# ---------------------------------------------------------------- pcfiles
step_pcfiles() {
  cd $STATE
  cat > $SYS/lib/pkgconfig/zlib.pc <<EOF
Name: zlib
Description: zlib compression library (QNX SDK)
Version: 1.2.11
Libs: -L$SDKLIB -lz
Cflags: -I$SDKINC
EOF
  cat > $SYS/lib/pkgconfig/freetype2.pc <<EOF
Name: FreeType 2
Description: A free, high-quality and portable font engine (QNX SDK)
Version: 2.10.4
Requires:
Libs: -L$SDKLIB -lfreetype
Cflags: -I$SDKINC/freetype2 -I$SDKINC
EOF
  cat > $SYS/lib/pkgconfig/expat.pc <<EOF
Name: expat
Description: expat XML parser (QNX SDK)
Version: 2.4.1
Libs: -L$SDKLIB -lexpat
Cflags: -I$SDKINC
EOF
  cat > $SYS/lib/pkgconfig/fontconfig.pc <<EOF
Name: FontConfig
Description: Font configuration and customization library (QNX SDK)
Version: 2.13.0
Requires: freetype2 expat
Libs: -L$SDKLIB -lfontconfig -lexpat -lfreetype
Cflags: -I$SDKINC/fontconfig
EOF
  cat > $SYS/lib/pkgconfig/libpng.pc <<EOF
Name: libpng
Description: Loadable PNG library (QNX SDK, libpng14)
Version: 1.4.22
Requires: zlib
Libs: -L$SDKLIB -lpng14
Cflags: -I$SDKINC/libpng14
EOF
  msg "pcfiles: wrote zlib/freetype2/expat/fontconfig/libpng .pc"
}

# ---------------------------------------------------------------- intl stub
step_intl() {
  mkdir -p $SRC/intl-stub && cd $SRC/intl-stub
  cat > intl_stub.c <<'EOF'
#include <stdio.h>
char *gettext(const char *msgid) { return (char *)msgid; }
char *dgettext(const char *domain, const char *msgid) { (void)domain; return (char *)msgid; }
char *dcgettext(const char *domain, const char *msgid, int category) { (void)domain; (void)category; return (char *)msgid; }
char *ngettext(const char *msgid, const char *msgid_plural, unsigned long n) { return (char *)(n == 1 ? msgid : msgid_plural); }
char *bindtextdomain(const char *domain, const char *dirname) { (void)domain; return (char *)dirname; }
char *textdomain(const char *domain) { (char *)domain; }
EOF
  sed -i 's/(char \*)domain;/(char *)domain; return (char *)domain;/' intl_stub.c
  $CR-gcc -O2 -fPIC -shared $CF -Wl,-soname,libintl.so -o $SYS/lib/libintl.so intl_stub.c
  msg "intl: built $SYS/lib/libintl.so"
}

# ---------------------------------------------------------------- icu host
step_icu_host() {
  rm -rf $SRC/icu && tar -C $SRC -xzf $SRC/icu4c-71_1-src.tgz
  mkdir -p $SRC/icu-host-build && cd $SRC/icu-host-build
  $SRC/icu/source/configure --prefix=$PB/icu-host --disable-shared --enable-static \
    --disable-extras --disable-samples --disable-tests --disable-dyload --disable-layoutex \
    > $LOGD/icu-host-configure.log 2>&1 || { tail -30 $LOGD/icu-host-configure.log; return 1; }
  make -j$JOBS > $LOGD/icu-host-make.log 2>&1 || { tail -30 $LOGD/icu-host-make.log; return 1; }
  make install > $LOGD/icu-host-install.log 2>&1
  msg "icu-host: OK"
}

# ---------------------------------------------------------------- icu arm
step_icu_arm() {
  [ -d $SRC/icu/source ] || { rm -rf $SRC/icu && tar -C $SRC -xzf $SRC/icu4c-71_1-src.tgz; }
  [ -d $SRC/icu-host-build ] || step_icu_host
  mkdir -p $SRC/icu-arm-build && cd $SRC/icu-arm-build
  CC="$CR-gcc" CXX="$CR-g++" AR="$CR-ar" RANLIB="$CR-ranlib" \
    CFLAGS="$CF" CXXFLAGS="$CXXF" LDFLAGS="$LD" \
    $SRC/icu/source/configure --host=arm-blackberry-qnx8eabi --build=x86_64-pc-linux-gnu \
    --prefix=$SYS --with-cross-build=$SRC/icu-host-build \
    --enable-shared --disable-static \
    --disable-extras --disable-samples --disable-tests --disable-dyload --disable-layoutex \
    > $LOGD/icu-arm-configure.log 2>&1 || { tail -40 $LOGD/icu-arm-configure.log; return 1; }
  make -j$JOBS > $LOGD/icu-arm-make.log 2>&1 || { tail -40 $LOGD/icu-arm-make.log; return 1; }
  make install > $LOGD/icu-arm-install.log 2>&1
  msg "icu-arm: OK"
}

# ---------------------------------------------------------------- openssl
step_openssl() {
  rm -rf $SRC/openssl-3.5.0 && tar -C $SRC -xzf $SRC/openssl-3.5.0.tar.gz
  cd $SRC/openssl-3.5.0
  ./Configure linux-armv4 --cross-compile-prefix=$CR- \
    --prefix=$SYS --openssldir=$SYS/ssl \
    no-asm no-tests no-apps no-docs no-async no-afalgeng shared \
    -march=armv7-a -mtune=cortex-a9 -mfpu=neon -mfloat-abi=softfp -shared-libgcc \
    -Wno-error=format -Wno-error=format-nonliteral -Wno-error=nonnull \
    -I$SYS/include -include $PB/webkit/qnx-compat/qnx_compat.h \
    -L$SYS/lib -Wl,-rpath-link,$SYS/lib:$SDKLIB:$SDKLIB2 \
    > $LOGD/openssl-configure.log 2>&1 || { tail -40 $LOGD/openssl-configure.log; return 1; }
  make -j$JOBS > $LOGD/openssl-make.log 2>&1 || { tail -40 $LOGD/openssl-make.log; return 1; }
  make install_sw > $LOGD/openssl-install.log 2>&1
  msg "openssl: OK"
}

# ---------------------------------------------------------------- libffi
step_libffi() {
  rm -rf $SRC/libffi-3.4.6 && tar -C $SRC -xzf $SRC/libffi-3.4.6.tar.gz
  cd $SRC/libffi-3.4.6
  ./configure --host=arm-blackberry-qnx8eabi --build=x86_64-pc-linux-gnu \
    --prefix=$SYS --disable-static --disable-docs \
    CC="$CR-gcc" CFLAGS="$CF" LDFLAGS="$LD" \
    > $LOGD/libffi-configure.log 2>&1 || { tail -30 $LOGD/libffi-configure.log; return 1; }
  make -j$JOBS > $LOGD/libffi-make.log 2>&1 || { tail -30 $LOGD/libffi-make.log; return 1; }
  make install > $LOGD/libffi-install.log 2>&1
  msg "libffi: OK"
}

# ---------------------------------------------------------------- pcre2
step_pcre2() {
  rm -rf $SRC/pcre2-10.44 && tar -C $SRC -xzf $SRC/pcre2-10.44.tar.gz
  cd $SRC/pcre2-10.44
  ./configure --host=arm-blackberry-qnx8eabi --build=x86_64-pc-linux-gnu \
    --prefix=$SYS --enable-pcre2-8 --enable-unicode --disable-static \
    --disable-pcre2grep-libz --disable-pcre2test-libreadline \
    CC="$CR-gcc" CXX="$CR-g++" CFLAGS="$CF" CXXFLAGS="$CXXF" LDFLAGS="$LD" \
    > $LOGD/pcre2-configure.log 2>&1 || { tail -30 $LOGD/pcre2-configure.log; return 1; }
  make -j$JOBS > $LOGD/pcre2-make.log 2>&1 || { tail -30 $LOGD/pcre2-make.log; return 1; }
  make install > $LOGD/pcre2-install.log 2>&1
  msg "pcre2: OK"
}

# ---------------------------------------------------------------- glib
step_glib() {
  rm -rf $SRC/glib-2.74.7 && tar -C $SRC -xf $SRC/glib-2.74.7.tar.xz
  cd $SRC/glib-2.74.7
  patch -p1 --forward < $PB/webkit/patches/0003-glib-2.74.7-qnx65.patch > $LOGD/glib-patch.log 2>&1
  sed "s|@PB_ROOT@|$PB|g" $PB/webkit/playbook-meson.cross.in > $PB/webkit/playbook-meson.cross
  rm -rf bld
  meson setup bld --cross-file $PB/webkit/playbook-meson.cross --prefix=$SYS \
    -Dselinux=disabled -Dlibmount=disabled -Dxattr=false -Dgtk_doc=false -Dman=false \
    -Dtests=false -Dinstalled_tests=false -Dsysprof=disabled -Dnls=disabled \
    -Dglib_debug=disabled -Doss_fuzz=disabled \
    > $LOGD/glib-setup.log 2>&1 || { tail -40 $LOGD/glib-setup.log; return 1; }
  ninja -C bld -j$JOBS > $LOGD/glib-make.log 2>&1 || { tail -40 $LOGD/glib-make.log; return 1; }
  meson install -C bld > $LOGD/glib-install.log 2>&1
  msg "glib: OK"
}

# ---------------------------------------------------------------- pixman
step_pixman() {
  rm -rf $SRC/pixman-0.42.2 && tar -C $SRC -xzf $SRC/pixman-0.42.2.tar.gz
  cd $SRC/pixman-0.42.2
  sed "s|@PB_ROOT@|$PB|g" $PB/webkit/playbook-meson.cross.in > $PB/webkit/playbook-meson.cross
  rm -rf bld
  meson setup bld --cross-file $PB/webkit/playbook-meson.cross --prefix=$SYS \
    -Dtests=disabled -Dopenmp=disabled \
    > $LOGD/pixman-setup.log 2>&1 || { tail -40 $LOGD/pixman-setup.log; return 1; }
  ninja -C bld -j$JOBS > $LOGD/pixman-make.log 2>&1 || { tail -40 $LOGD/pixman-make.log; return 1; }
  meson install -C bld > $LOGD/pixman-install.log 2>&1
  msg "pixman: OK"
}

# ---------------------------------------------------------------- cairo
step_cairo() {
  rm -rf $SRC/cairo-1.16.0 && tar -C $SRC -xf $SRC/cairo-1.16.0.tar.xz
  cd $SRC/cairo-1.16.0
  ./configure --host=arm-blackberry-qnx8eabi --build=x86_64-pc-linux-gnu \
    --prefix=$SYS --disable-static \
    --enable-ft --enable-fc --enable-gobject=no \
    --disable-svg --disable-pdf --disable-ps --disable-script --disable-interpreter \
    --disable-tee --disable-valgrind --disable-symbol-lookup --disable-trace \
    --disable-xlib --disable-xcb --disable-quartz-image --disable-beos \
    --disable-directfb --disable-win32 --disable-os2 --disable-gl \
    --disable-egl --disable-glesv2 --disable-glesv3 \
    CC="$CR-gcc" CFLAGS="$CF" LDFLAGS="$LD" \
    > $LOGD/cairo-configure.log 2>&1 || { tail -40 $LOGD/cairo-configure.log; return 1; }
  make -j$JOBS > $LOGD/cairo-make.log 2>&1 || { tail -40 $LOGD/cairo-make.log; return 1; }
  make install > $LOGD/cairo-install.log 2>&1
  msg "cairo: OK"
}

# ---------------------------------------------------------------- harfbuzz
step_harfbuzz() {
  rm -rf $SRC/harfbuzz-8.3.0 && tar -C $SRC -xf $SRC/harfbuzz-8.3.0.tar.xz
  cd $SRC/harfbuzz-8.3.0
  sed "s|@PB_ROOT@|$PB|g" $PB/webkit/playbook-meson.cross.in > $PB/webkit/playbook-meson.cross
  rm -rf bld
  meson setup bld --cross-file $PB/webkit/playbook-meson.cross --prefix=$SYS \
    -Dtests=disabled -Ddocs=disabled -Dutilities=disabled -Dbenchmark=disabled \
    -Dglib=enabled -Dfreetype=enabled -Dicu=enabled -Dcairo=disabled \
    -Dgobject=disabled -Dintrospection=disabled -Dexperimental_api=false \
    > $LOGD/harfbuzz-setup.log 2>&1 || { tail -40 $LOGD/harfbuzz-setup.log; return 1; }
  ninja -C bld -j$JOBS > $LOGD/harfbuzz-make.log 2>&1 || { tail -40 $LOGD/harfbuzz-make.log; return 1; }
  meson install -C bld > $LOGD/harfbuzz-install.log 2>&1
  msg "harfbuzz: OK"
}

# ---------------------------------------------------------------- libxml2
step_libxml2() {
  rm -rf $SRC/libxml2-2.9.14 $SRC/libxml2-v2.9.14 && tar -C $SRC -xzf $SRC/libxml2-2.9.14.tar.gz
  mv $SRC/libxml2-v2.9.14 $SRC/libxml2-2.9.14
  cd $SRC/libxml2-2.9.14
  autoreconf -fi > $LOGD/libxml2-autogen.log 2>&1 || { tail -30 $LOGD/libxml2-autogen.log; return 1; }
  ./configure --host=arm-blackberry-qnx8eabi --build=x86_64-pc-linux-gnu \
    --prefix=$SYS --disable-static --without-python --without-lzma --without-ftp --without-http \
    CC="$CR-gcc" CFLAGS="$CF" LDFLAGS="$LD" \
    > $LOGD/libxml2-configure.log 2>&1 || { tail -30 $LOGD/libxml2-configure.log; return 1; }
  make -j$JOBS > $LOGD/libxml2-make.log 2>&1 || { tail -30 $LOGD/libxml2-make.log; return 1; }
  make install > $LOGD/libxml2-install.log 2>&1
  msg "libxml2: OK"
}

# ---------------------------------------------------------------- libwebp
step_libwebp() {
  rm -rf $SRC/libwebp-1.4.0 && tar -C $SRC -xzf $SRC/libwebp-1.4.0.tar.gz
  cd $SRC/libwebp-1.4.0
  ./configure --host=arm-blackberry-qnx8eabi --build=x86_64-pc-linux-gnu \
    --prefix=$SYS --enable-libwebpdemux --enable-libwebpmux --disable-static \
    CC="$CR-gcc" CFLAGS="$CF" LDFLAGS="$LD" \
    > $LOGD/libwebp-configure.log 2>&1 || { tail -30 $LOGD/libwebp-configure.log; return 1; }
  make -j$JOBS > $LOGD/libwebp-make.log 2>&1 || { tail -30 $LOGD/libwebp-make.log; return 1; }
  make install > $LOGD/libwebp-install.log 2>&1
  msg "libwebp: OK"
}

# ---------------------------------------------------------------- libgpg-error
step_libgpgerror() {
  rm -rf $SRC/libgpg-error-1.51 && tar -C $SRC -xjf $SRC/libgpg-error-1.51.tar.bz2
  cd $SRC/libgpg-error-1.51
  # gpg-error never supported QNX: mkheader demands syscfg/lock-obj-pub.qnx.h
  # for cross builds. Supply a pthread layout (QNX pthread_mutex_t = 8 bytes,
  # 24-byte priv area copied from arm-unknown-linux-gnueabi, plenty).
  cat > src/syscfg/lock-obj-pub.qnx.h <<LOCKEOF
typedef struct
{
  long _vers;
  union {
    volatile char _priv[24];
    long _x_align;
    long *_xp_align;
  } u;
} gpgrt_lock_t;

#define GPGRT_LOCK_INITIALIZER {1,{{0,0,0,0,0,0,0,0, \
                                    0,0,0,0,0,0,0,0, \
                                    0,0,0,0,0,0,0,0}}}
LOCKEOF
  # gnulib c_undeclared_builtin_options probe wants "(void) strchr" to fail
  # compilation; our force-included qnx_compat.h pulls in <string.h> so it
  # never does. Hosted target => 'none needed' is the correct answer.
  ./configure --host=arm-blackberry-qnx8eabi --build=x86_64-pc-linux-gnu \
    --prefix=$SYS --disable-static \
    ac_cv_c_undeclared_builtin_options='none needed' \
    CC="$CR-gcc" CFLAGS="$CF" LDFLAGS="$LD" \
    > $LOGD/gpgerror-configure.log 2>&1 || { tail -30 $LOGD/gpgerror-configure.log; return 1; }
  make -j$JOBS > $LOGD/gpgerror-make.log 2>&1 || { tail -30 $LOGD/gpgerror-make.log; return 1; }
  make install > $LOGD/gpgerror-install.log 2>&1
  msg "libgpg-error: OK"
}

# ---------------------------------------------------------------- libtasn1
step_libtasn1() {
  rm -rf $SRC/libtasn1-4.19.0 && tar -C $SRC -xzf $SRC/libtasn1-4.19.0.tar.gz
  cd $SRC/libtasn1-4.19.0
  ./configure --host=arm-blackberry-qnx8eabi --build=x86_64-pc-linux-gnu \
    --prefix=$SYS --disable-static --disable-doc \
    ac_cv_c_undeclared_builtin_options='none needed' \
    CC="$CR-gcc" CFLAGS="$CF" LDFLAGS="$LD" \
    > $LOGD/libtasn1-configure.log 2>&1 || { tail -30 $LOGD/libtasn1-configure.log; return 1; }
  # gnulib manywarnings probe (gcc -E | grep -v) captures QNX sys/types.h
  # typedefs as 'flags' (our -include qnx_compat.h); blank the variable.
  find . -name Makefile -exec sed -i 's/^GL_CFLAG_GNULIB_WARNINGS = .*/GL_CFLAG_GNULIB_WARNINGS =/' {} +
  make -j$JOBS > $LOGD/libtasn1-make.log 2>&1 || { tail -30 $LOGD/libtasn1-make.log; return 1; }
  make install > $LOGD/libtasn1-install.log 2>&1
  msg "libtasn1: OK"
}

# ---------------------------------------------------------------- libgcrypt
step_libgcrypt() {
  rm -rf $SRC/libgcrypt-1.10.3 && tar -C $SRC -xjf $SRC/libgcrypt-1.10.3.tar.bz2
  cd $SRC/libgcrypt-1.10.3
  ./configure --host=arm-blackberry-qnx8eabi --build=x86_64-pc-linux-gnu \
    --prefix=$SYS --disable-static --with-gpg-error-prefix=$SYS \
    --disable-asm --disable-padlock-support \
    ac_cv_c_undeclared_builtin_options='none needed' \
    CC="$CR-gcc" CFLAGS="$CF -I$SYS/include" LDFLAGS="$LD" \
    > $LOGD/libgcrypt-configure.log 2>&1 || { tail -40 $LOGD/libgcrypt-configure.log; return 1; }
  make -j$JOBS > $LOGD/libgcrypt-make.log 2>&1 || { tail -40 $LOGD/libgcrypt-make.log; return 1; }
  make install > $LOGD/libgcrypt-install.log 2>&1
  msg "libgcrypt: OK"
}

# ---------------------------------------------------------------- libpsl
step_libpsl() {
  rm -rf $SRC/libpsl-0.21.5 && tar -C $SRC -xzf $SRC/libpsl-0.21.5.tar.gz
  cd $SRC/libpsl-0.21.5
  ./configure --host=arm-blackberry-qnx8eabi --build=x86_64-pc-linux-gnu \
    --prefix=$SYS --disable-static \
    ac_cv_c_undeclared_builtin_options='none needed' \
    CC="$CR-gcc" CFLAGS="$CF" LDFLAGS="$LD" \
    > $LOGD/libpsl-configure.log 2>&1 || { tail -30 $LOGD/libpsl-configure.log; return 1; }
  make -j$JOBS > $LOGD/libpsl-make.log 2>&1 || { tail -30 $LOGD/libpsl-make.log; return 1; }
  make install > $LOGD/libpsl-install.log 2>&1
  msg "libpsl: OK"
}

# ---------------------------------------------------------------- nghttp2
step_nghttp2() {
  rm -rf $SRC/nghttp2-1.64.0 && tar -C $SRC -xf $SRC/nghttp2-1.64.0.tar.xz
  cd $SRC/nghttp2-1.64.0
  ./configure --host=arm-blackberry-qnx8eabi --build=x86_64-pc-linux-gnu \
    --prefix=$SYS --disable-static --enable-lib-only \
    ac_cv_c_undeclared_builtin_options='none needed' \
    CC="$CR-gcc" CFLAGS="$CF" LDFLAGS="$LD" \
    > $LOGD/nghttp2-configure.log 2>&1 || { tail -30 $LOGD/nghttp2-configure.log; return 1; }
  make -j$JOBS > $LOGD/nghttp2-make.log 2>&1 || { tail -30 $LOGD/nghttp2-make.log; return 1; }
  make install > $LOGD/nghttp2-install.log 2>&1
  msg "nghttp2: OK"
}

# ---------------------------------------------------------------- libsoup
step_libsoup() {
  rm -rf $SRC/libsoup-3.2.3 && tar -C $SRC -xf $SRC/libsoup-3.2.3.tar.xz
  cd $SRC/libsoup-3.2.3
  patch -p1 --forward < $PB/webkit/patches/0004-libsoup-3.2.3-http2-qnx65.patch > $LOGD/libsoup-patch.log 2>&1
  sed "s|@PB_ROOT@|$PB|g" $PB/webkit/playbook-meson.cross.in > $PB/webkit/playbook-meson.cross
  rm -rf bld
  meson setup bld --cross-file $PB/webkit/playbook-meson.cross --prefix=$SYS \
    -Dtests=false -Dvapi=disabled -Dgssapi=disabled -Dntlm=disabled \
    -Dsysprof=disabled -Dtls_check=false -Ddocs=disabled \
    > $LOGD/libsoup-setup.log 2>&1 || { tail -40 $LOGD/libsoup-setup.log; return 1; }
  ninja -C bld -j$JOBS > $LOGD/libsoup-make.log 2>&1 || { tail -40 $LOGD/libsoup-make.log; return 1; }
  meson install -C bld > $LOGD/libsoup-install.log 2>&1
  msg "libsoup: OK"
}

# ---------------------------------------------------------------- glib-networking
step_glibnetworking() {
  rm -rf $SRC/glib-networking-2.74.0 && tar -C $SRC -xf $SRC/glib-networking-2.74.0.tar.xz
  cd $SRC/glib-networking-2.74.0
  sed "s|@PB_ROOT@|$PB|g" $PB/webkit/playbook-meson.cross.in > $PB/webkit/playbook-meson.cross
  rm -rf bld
  meson setup bld --cross-file $PB/webkit/playbook-meson.cross --prefix=$SYS \
    -Dopenssl=enabled -Dgnutls=disabled -Dlibproxy=disabled -Dgnome_proxy=disabled \
    -Dinstalled_tests=false \
    > $LOGD/glibnetworking-setup.log 2>&1 || { tail -40 $LOGD/glibnetworking-setup.log; return 1; }
  ninja -C bld -j$JOBS > $LOGD/glibnetworking-make.log 2>&1 || { tail -40 $LOGD/glibnetworking-make.log; return 1; }
  meson install -C bld > $LOGD/glibnetworking-install.log 2>&1
  msg "glib-networking: OK"
}

# ---------------------------------------------------------------- libxkbcommon
step_libxkbcommon() {
  rm -rf $SRC/libxkbcommon-1.6.0 && tar -C $SRC -xf $SRC/libxkbcommon-1.6.0.tar.xz
  cd $SRC/libxkbcommon-1.6.0
  sed "s|@PB_ROOT@|$PB|g" $PB/webkit/playbook-meson.cross.in > $PB/webkit/playbook-meson.cross
  rm -rf bld
  meson setup bld --cross-file $PB/webkit/playbook-meson.cross --prefix=$SYS \
    -Denable-x11=false -Denable-wayland=false -Denable-docs=false \
    -Denable-bash-completion=false -Dxkb-config-root=/usr/share/X11/xkb \
    > $LOGD/xkbcommon-setup.log 2>&1 || { tail -40 $LOGD/xkbcommon-setup.log; return 1; }
  ninja -C bld -j$JOBS > $LOGD/xkbcommon-make.log 2>&1 || { tail -40 $LOGD/xkbcommon-make.log; return 1; }
  meson install -C bld > $LOGD/xkbcommon-install.log 2>&1
  msg "libxkbcommon: OK"
}

# ---------------------------------------------------------------- libepoxy
step_libepoxy() {
  rm -rf $SRC/libepoxy-1.5.10 && tar -C $SRC -xzf $SRC/libepoxy-1.5.10.tar.gz
  cd $SRC/libepoxy-1.5.10
  sed "s|@PB_ROOT@|$PB|g" $PB/webkit/playbook-meson.cross.in > $PB/webkit/playbook-meson.cross
  rm -rf bld
  meson setup bld --cross-file $PB/webkit/playbook-meson.cross --prefix=$SYS \
    -Dglx=no -Dx11=false -Degl=yes -Dtests=false \
    > $LOGD/libepoxy-setup.log 2>&1 || { tail -40 $LOGD/libepoxy-setup.log; return 1; }
  ninja -C bld -j$JOBS > $LOGD/libepoxy-make.log 2>&1 || { tail -40 $LOGD/libepoxy-make.log; return 1; }
  meson install -C bld > $LOGD/libepoxy-install.log 2>&1
  msg "libepoxy: OK"
}

# ---------------------------------------------------------------- libwpe
step_libwpe() {
  rm -rf $SRC/libwpe-1.14.2 && tar -C $SRC -xf $SRC/libwpe-1.14.2.tar.xz
  cd $SRC/libwpe-1.14.2
  sed "s|@PB_ROOT@|$PB|g" $PB/webkit/playbook-meson.cross.in > $PB/webkit/playbook-meson.cross
  rm -rf bld
  meson setup bld --cross-file $PB/webkit/playbook-meson.cross --prefix=$SYS \
    > $LOGD/libwpe-setup.log 2>&1 || { tail -40 $LOGD/libwpe-setup.log; return 1; }
  ninja -C bld -j$JOBS > $LOGD/libwpe-make.log 2>&1 || { tail -40 $LOGD/libwpe-make.log; return 1; }
  meson install -C bld > $LOGD/libwpe-install.log 2>&1
  msg "libwpe: OK"
}

# ---------------------------------------------------------------- sqlite shim
step_sqlite() {
  cd $PB/webkit
  SDK_ARM="$TC/arm-blackberry-qnx8eabi"
  $CR-gcc -O2 -fPIC -shared -shared-libgcc $CF \
    -I$SYS/include \
    $PB/webkit/pb-browser/sqlite_icu_shim.c \
    -Wl,--whole-archive "$SDK_ARM/usr/lib/libsqlite3S.a" -Wl,--no-whole-archive \
    -L$SYS/lib -licui18n -licuuc -licudata \
    -Wl,-soname,libsqlite3.so.1 \
    -o $SYS/lib/libsqlite3.so.1
  ln -sf libsqlite3.so.1 $SYS/lib/libsqlite3.so
  msg "sqlite shim: OK -> $SYS/lib/libsqlite3.so.1"
}

# ================================================================= dispatch
STEPS="qnxcompat pcfiles intl icu_host icu_arm openssl libffi pcre2 glib pixman cairo harfbuzz libxml2 libwebp libgpgerror libtasn1 libgcrypt libpsl nghttp2 libsoup glibnetworking libxkbcommon libepoxy libwpe sqlite"

case "${1:-list}" in
  list) echo "steps: $STEPS"; exit 0 ;;
esac

# pkg-config used by cairo (host binary, sysroot libdir)
export PKG_CONFIG_LIBDIR=$SYS/lib/pkgconfig
export PKG_CONFIG=/usr/bin/pkg-config

if [ "$1" = "all" ]; then
  for s in $STEPS; do
    if [ -f "$STATE/$s.done" ]; then msg "$s: already done, skipping"; continue; fi
    if "step_$s" && touch "$STATE/$s.done"; then continue; else msg "STOP at $s"; exit 1; fi
  done
  msg "ALL DEPS DONE"
  exit 0
fi

if declare -f "step_$1" > /dev/null; then
  if "step_$1" && touch "$STATE/$1.done"; then msg "$1 DONE"; exit 0; else msg "$1 FAILED"; exit 1; fi
else
  echo "unknown step: $1"; exit 1
fi