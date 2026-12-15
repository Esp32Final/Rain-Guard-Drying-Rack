from django.contrib import admin
from django.contrib.auth import views as auth_views
from django.urls import include, path

from devices.auth import LimitedAuthForm, reset_password

urlpatterns = [
    path("admin/", admin.site.urls),
    path("login/", auth_views.LoginView.as_view(authentication_form=LimitedAuthForm), name="login"),
    path("reset/", reset_password, name="reset_password"),
    path("logout/", auth_views.LogoutView.as_view(), name="logout"),
    path("", include("devices.urls")),
]
