import sys
import sysconfig

from setuptools import Extension, setup
from setuptools.command.build_ext import build_ext


class BuildExt(build_ext):
    def finalize_options(self) -> None:
        super().finalize_options()
        if self.editable_mode and self.get_finalized_command('editable_wheel').mode == 'strict':
            # The strict editable tree can copy these outputs from build_lib.
            self.inplace = False

    def build_extension(self, ext: Extension) -> None:
        if sys.platform == 'win32' and sysconfig.get_config_var('Py_GIL_DISABLED'):
            ext.define_macros.append(('Py_GIL_DISABLED', '1'))
        if ext.name == 'collex.identity._identity' and self.compiler.compiler_type in {
            'unix',
            'mingw32',
        }:
            ext.extra_compile_args.append('-fvisibility=hidden')
        super().build_extension(ext)


setup(
    cmdclass={'build_ext': BuildExt},
    ext_modules=[
        Extension(
            'collex._ordered',
            ['src/collex/ordered.c'],
            depends=['src/collex/compat.h', 'src/collex/ordered.h', 'src/collex/iteritems.h'],
        ),
        Extension(
            'collex.identity._identity',
            [
                'src/collex/identity/dict.c',
                'src/collex/identity/views.c',
                'src/collex/identity/set.c',
            ],
            depends=[
                'src/collex/compat.h',
                'src/collex/identity/dict.h',
                'src/collex/identity/set.h',
                'src/collex/iteritems.h',
            ],
        ),
        Extension('collex._proxy', ['src/collex/proxy.c']),
    ],
)
