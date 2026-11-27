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
        Extension('collex._ordered', ['src/collex/_ordered.c']),
        Extension(
            'collex._identity._collections',
            [
                'src/collex/_identity/dict.c',
                'src/collex/_identity/views.c',
                'src/collex/_identity/set.c',
            ],
            depends=['src/collex/_identity/table.h'],
        ),
        Extension('collex._proxy', ['src/collex/_proxy.c']),
    ],
)
