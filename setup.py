from setuptools import Extension, setup
from setuptools.command.build_ext import build_ext


class BuildExt(build_ext):
    def finalize_options(self) -> None:
        super().finalize_options()
        if self.editable_mode and self.get_finalized_command('editable_wheel').mode == 'strict':
            # The strict editable tree can copy these outputs from build_lib.
            self.inplace = False


setup(
    cmdclass={'build_ext': BuildExt},
    ext_modules=[
        Extension('collex._ordered', ['src/collex/ordered.c']),
        Extension(
            'collex.identity._identity',
            [
                'src/collex/identity/dict.c',
                'src/collex/identity/views.c',
                'src/collex/identity/set.c',
            ],
            depends=['src/collex/identity/dict.h', 'src/collex/identity/set.h'],
        ),
        Extension('collex._proxy', ['src/collex/proxy.c']),
    ],
)
