from django.urls import path
from . import views

from .account import account

urlpatterns = [
    path("", views.landing, name="landing"),
    path("signup/", views.signup, name="signup"),
    path("dashboard/", views.index, name="index"),
    path("account/", account, name="account"),
    path("api/users/", views.users_collection, name="users"),
    path("api/users/<int:pk>/", views.user_detail, name="user_detail"),
    path("api/devices/", views.devices_collection, name="devices"),
    path("api/devices/claim/", views.device_claim, name="device_claim"),
    path("api/devices/<int:pk>/release/", views.device_release, name="device_release"),
    path("api/devices/<int:pk>/", views.device_detail, name="device_detail"),
    path("api/devices/<int:pk>/command/", views.device_command, name="device_command"),
    path("api/devices/<int:pk>/key/", views.device_new_key, name="device_new_key"),
    path("api/activity/", views.activity_all, name="activity_all"),
    path("api/devices/<int:pk>/log/", views.device_log, name="device_log"),
    path("api/esp/sync/", views.esp_sync, name="esp_sync"),
]
